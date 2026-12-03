# `ws-config-cpp23`

Domain-free C++23 configuration library providing both:

1. **Three-tier typed configuration loader** — code defaults < system/developer JSON < user override JSON, with strict schema & Tier-3 user-override whitelist enforcement and field-level hot-reload diffing (`hot_updates` vs `restart_required`).
2. **Low-level JSON config primitives** — exception-free JSON file loading (`load_json`), recursive JSON tree merging (`deep_merge`), and declarative JSON-Schema-vocabulary validation with in-place defaults (`validate_json_schema`).

All public APIs are exception-free at the boundary and return `ws::ConfigResult<T>` (`ws::Result<T, ws::ConfigErrorCode>`).

---

## Public Headers & Targets

- **Headers:**
  - `#include <ws/config/config_error.h>` — `ConfigErrorCode`, `ConfigError`, `ConfigResult<T>`, `to_string`, `format_config_error`
  - `#include <ws/config/config_loader.h>` — `ValueType`, `ConfigTier`, `FieldSpec`, `FieldValidator`, `make_validator`, `ConfigSchema`, `Config`, `FieldChange`, `ConfigDiff`, `ReloadResult`, `load_from_*`, `diff_configs`, `reload_from_*`, `load_json`, `deep_merge`, `validate_json_schema`
- **Namespaces:** All symbols live in `namespace ws::core::config` and are re-exported into `namespace ws`.
- **CMake Targets:** `ws-config-cpp23` (`STATIC`, `cxx_std_23`) and alias `ws::config`.

---

## Dependencies & CMake Consumption

`ws-config-cpp23` links two **`PUBLIC`** dependencies (their headers are part of the public API):

| Dependency | Target | How `CMakeLists.txt` resolves it |
|---|---|---|
| `ws-error-cpp23` (`>= v0.2.0`) | `ws-error-cpp23` / `ws::error` | Uses an existing `ws-error-cpp23` target if already defined; otherwise searches in order: `-DWS_ERROR_SOURCE_DIR=<path>`, `$ENV{WS_ROOT}/ws-libs/ws-error-cpp23`, then `../ws-error-cpp23`. |
| `nlohmann/json` (**REQUIRED `PUBLIC`**) | `nlohmann_json::nlohmann_json` | Uses an existing `nlohmann_json::nlohmann_json` target if already defined; otherwise calls **`find_package(nlohmann_json CONFIG REQUIRED)`**. Consumers must either have `nlohmann_json` installed on `CMAKE_PREFIX_PATH` or declare it via `FetchContent` before adding `ws-config-cpp23`. |
| Catch2 v3 (tests only) | `Catch2::Catch2WithMain` | Required only when `WS_CONFIG_BUILD_TESTS=ON` (defaults to `ON` when top-level, `OFF` when consumed via `add_subdirectory`). |

### Consuming via `add_subdirectory`

```cmake
# Ensure nlohmann_json is discoverable via find_package(nlohmann_json CONFIG REQUIRED)
# (or provide nlohmann_json::nlohmann_json beforehand via FetchContent).
find_package(nlohmann_json CONFIG REQUIRED)

# Optional: either add ws-error-cpp23 yourself, set -DWS_ERROR_SOURCE_DIR=<path>,
# or export WS_ROOT containing ws-libs/ws-error-cpp23.
add_subdirectory(external/ws-error-cpp23)
add_subdirectory(external/ws-config-cpp23)

target_link_libraries(your_target PRIVATE ws::config)
```

### Consuming with `-DWS_ERROR_SOURCE_DIR` or `$ENV{WS_ROOT}`

```bash
# Explicit override (takes precedence over WS_ROOT and ../ws-error-cpp23):
cmake -S . -B build -DWS_ERROR_SOURCE_DIR=/path/to/ws-error-cpp23

# Or via shared workspace root containing $WS_ROOT/ws-libs/ws-error-cpp23:
WS_ROOT=/path/to/workspace cmake -S . -B build
```

### CMake Options

- `WS_CONFIG_BUILD_TESTS` — defaults to `ON` when `ws-config-cpp23` is the top-level project, `OFF` when consumed as a subproject.
- `WS_CONFIG_DEFAULT_TEST_TIMEOUT` — default CTest timeout in seconds (`5` default; `15` in sanitizer presets).
- `WS_ERROR_SOURCE_DIR` — optional cache path override to locate `ws-error-cpp23` when the target is not already defined.

---

## Error Model

All fallible operations return `ws::ConfigResult<T>` (`ws::Result<T, ws::ConfigErrorCode>`):

| `ConfigErrorCode` | Meaning |
|---|---|
| `FileNotFound` | Config or JSON file path does not exist. |
| `ParseError` | Malformed JSON, empty JSON input, or duplicate resolved key within a single tier. |
| `InvalidSchema` | Schema definition itself is invalid (bad key syntax, duplicate/conflicting keys, invalid defaults, or malformed JSON-Schema node/keyword). |
| `UnknownKey` | Key is not declared in `ConfigSchema`, or disallowed by `additionalProperties: false`. |
| `NotWhitelisted` | Tier-3 user override attempts to modify a field with `user_whitelisted == false`. |
| `TypeMismatch` | Value JSON type does not match `FieldSpec.type` or JSON-Schema `type`. |
| `ValidationFailed` | Custom `FieldValidator` returned a failure reason (or threw `std::exception`), or a required snapshot key is missing in `diff_configs`. |
| `IoError` | Filesystem stat/open/read failure (e.g. path is a directory or unreadable). |
| `MissingRequired` | A key listed in JSON-Schema `required` is absent. |
| `EnumViolation` | A value is not one of the permitted entries in JSON-Schema `enum`. |

Use `ws::format_config_error(err)` to format `code`, `message`, `source`, and any `context` entries attached via `ws::with_context` / `ws::append_context`.

---

## `FieldSpec.key` Behavior (Flat Keys vs Nested Dot-Paths)

For the three-tier `ConfigSchema` API:

- **Key syntax:** `FieldSpec.key` accepts single-segment flat keys (e.g. `"port"`) or dot-separated nested paths (e.g. `"transport.port"`, `"logging.level"`). Keys must be non-empty, contain no whitespace, have no leading/trailing `.`, and have no consecutive `..`.
- **No prefix conflicts:** Every `FieldSpec.key` must be unique and cannot also be a prefix of another key (e.g. declaring both `"transport"` and `"transport.port"` fails `ConfigSchema::create` with `ConfigErrorCode::InvalidSchema`).
- **Flexible JSON input:** Tier-2 and Tier-3 JSON objects may express dotted schema keys either as **nested JSON objects** (`{"transport": {"port": 9090}}`) or as **flat dotted keys** (`{"transport.port": 9090}`). Supplying both forms for the same resolved key in the same tier fails loud with `ConfigErrorCode::ParseError`.
- **Lookup & serialization:**
  - `Config::get_*("transport.port")` and `Config::tier_of("transport.port")` always look up by the exact `FieldSpec.key` string.
  - `Config::to_json()` reconstructs dotted keys back into nested JSON objects (`{"transport": {"port": 9090}}`).

---

## Quickstart 1: Three-Tier Schema, Whitelist & Hot-Reload `ConfigDiff`

```cpp
#include <ws/config/config_loader.h>

#include <cstdint>
#include <iostream>

int main() {
  // 1. Define the schema (Tier-1 defaults + Tier-3 whitelist + restart policy).
  auto schema_res = ws::ConfigSchema::create({
      ws::FieldSpec{
          .key = "transport.port",
          .type = ws::ValueType::Int,
          .default_value = 8080,
          .user_whitelisted = false,  // Tier 2 (system) only; Tier 3 (user) fails with NotWhitelisted
          .requires_restart = true,
          .validator = ws::make_validator(
              [](const nlohmann::json& v) {
                const auto port = v.get<std::int64_t>();
                return port >= 1 && port <= 65535;
              },
              "port must be in [1, 65535]"),
      },
      ws::FieldSpec{
          .key = "logging.level",
          .type = ws::ValueType::String,
          .default_value = "info",
          .user_whitelisted = true,   // Allowed in Tier 3 (user)
          .requires_restart = false,  // Safe to hot-reload
          .validator = ws::make_validator(
              [](const nlohmann::json& v) {
                const auto& s = v.get_ref<const std::string&>();
                return s == "debug" || s == "info" || s == "warn" || s == "error";
              },
              "must be one of debug, info, warn, error"),
      },
  });
  if (!schema_res) {
    std::cerr << ws::format_config_error(schema_res.error()) << '\n';
    return 1;
  }

  // 2. Load Tier 1 (defaults) < Tier 2 (system) < Tier 3 (user).
  const std::string_view system_json = R"({"transport": {"port": 9090}})";
  const std::string_view user_json = R"({"logging": {"level": "debug"}})";

  auto initial = ws::load_from_strings(*schema_res, system_json, user_json);
  if (!initial) {
    std::cerr << ws::format_config_error(initial.error()) << '\n';
    return 1;
  }
  const std::int64_t port = initial->get_int("transport.port").value();   // 9090 (Tier 2)
  const std::string level = initial->get_string("logging.level").value(); // "debug" (Tier 3)
  (void)port;
  (void)level;

  // 3. Hot-reload and inspect field-level diff (hot_updates vs restart_required).
  const std::string_view next_user_json = R"({"logging": {"level": "warn"}})";
  auto reloaded = ws::reload_from_strings(*initial, *schema_res, system_json, next_user_json);
  if (!reloaded) {
    std::cerr << ws::format_config_error(reloaded.error()) << '\n';
    return 1;
  }

  for (const auto& change : reloaded->diff.hot_updates) {
    std::cout << "hot update: " << change.key << " -> " << change.new_value << '\n';
  }
  if (reloaded->diff.needs_restart()) {
    std::cout << "restart required for " << reloaded->diff.restart_required.size() << " field(s)\n";
  }
  return 0;
}
```

---

## Quickstart 2: Low-Level JSON Primitives (`load_json`, `deep_merge`, `validate_json_schema`)

Use these primitives directly when you want file loading, recursive object merging, and declarative JSON-Schema validation without the three-tier `ConfigSchema` wrapper:

```cpp
#include <ws/config/config_loader.h>

#include <iostream>

int main() {
  // 1. Exception-free JSON file loading (comments supported; exact path in error.source).
  auto base = ws::load_json("config/base.json");
  if (!base) {
    std::cerr << ws::format_config_error(base.error()) << '\n';
    return 1;
  }
  auto override_doc = ws::load_json("config/override.json");
  if (!override_doc) {
    std::cerr << ws::format_config_error(override_doc.error()) << '\n';
    return 1;
  }

  // 2. Recursive JSON object merge (override_doc wins; arrays/scalars replaced outright).
  nlohmann::json effective = ws::deep_merge(*base, *override_doc);

  // 3. Declarative JSON-Schema validation with in-place default application.
  const nlohmann::json schema = nlohmann::json::parse(R"({
    "type": "object",
    "required": ["data_dir"],
    "additionalProperties": false,
    "properties": {
      "data_dir": { "type": "string" },
      "port": { "type": "integer", "enum": [8080, 9090], "default": 8080 },
      "app": {
        "type": "object",
        "properties": {
          "server": {
            "type": "object",
            "properties": {
              "depth": { "type": "integer", "default": 3 }
            }
          }
        }
      }
    }
  })");

  if (auto valid = ws::validate_json_schema(effective, schema); !valid) {
    // valid.error().source holds the exact dotted field path (e.g. "app.server.depth").
    // On failure, `effective` is left unmodified.
    std::cerr << ws::format_config_error(valid.error()) << '\n';
    return 1;
  }

  std::cout << "effective port=" << effective.at("port")
            << " depth=" << effective.at("app").at("server").at("depth") << '\n';
  return 0;
}
```

### Supported `validate_json_schema` Keywords

- `type`: `"object"`, `"array"`, `"string"`, `"integer"`, `"number"`, `"boolean"`, `"null"`
- `required`: array of required property names (checked before applying defaults)
- `properties`: map of property name to subschema object
- `default`: applied in-place to absent optional fields (including creating missing ancestor objects strictly along paths to declared defaults; untouched on validation failure)
- `enum`: array of permitted JSON values
- `additionalProperties`: `false` (unknown keys fail with `ConfigErrorCode::UnknownKey`), `true`, or a subschema object applied to extra keys
- `items`: subschema object applied to every element of an array (error paths use `field[index]`)

Every validation failure populates `error.source` with the exact dotted field path (e.g. `app.server.port` or `servers[1].port`) and `error.message` with the failure reason.

---

## Standalone Build, Test & Presets

Available CMake presets in `CMakePresets.json`: `debug`, `release`, `asan`, `tsan`, `clang-debug`.

```bash
cmake --preset debug -DWS_ERROR_SOURCE_DIR=/path/to/ws-error-cpp23
cmake --build --preset debug
ctest --preset debug
```
