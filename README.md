# `ws-config-cpp23`

Domain-free C++23 three-tier configuration loader, strict schema & whitelist validator, and field-level hot-reload differ.

## Features

- **Three-tier precedence:** `Tier 1 (code defaults)` < `Tier 2 (system/developer JSON)` < `Tier 3 (user override JSON)`.
- **Strict schema & fail-loud validation:** Unknown keys (`UnknownKey`), non-whitelisted Tier-3 user overrides (`NotWhitelisted`), type mismatches (`TypeMismatch`), malformed JSON (`ParseError`), missing files (`FileNotFound`), I/O failures (`IoError`), custom validator failures (`ValidationFailed`), and invalid schemas (`InvalidSchema`) all fail explicitly with pinpointing key/source diagnostics.
- **Exception-free public boundaries:** All JSON parsing, filesystem I/O, and validator errors return `ws::ConfigResult<T>` (`ws::Result<T, ws::ConfigErrorCode>`).
- **Field-level hot-reload diffing:** `ws::diff_configs(current, next, schema)` and `ws::reload_from_*` separate changed fields into `hot_updates` (`requires_restart == false`) and `restart_required` (`requires_restart == true`) while enforcing the Tier-3 whitelist on every reload.

## Public Headers

- `<ws/config/config_error.h>` — `ws::core::config::ConfigErrorCode`, `ws::ConfigError`, `ws::ConfigResult<T>`, `ws::format_config_error`
- `<ws/config/config_loader.h>` — `ws::ValueType`, `ws::ConfigTier`, `ws::FieldSpec`, `ws::ConfigSchema`, `ws::Config`, `ws::FieldChange`, `ws::ConfigDiff`, `ws::ReloadResult`, `ws::load_from_*`, `ws::diff_configs`, `ws::reload_from_*`

## CMake Integration

Targets exported:
- `ws-config-cpp23` (static library, `cxx_std_23`)
- `ws::config` (alias to `ws-config-cpp23`)

Options:
- `WS_CONFIG_BUILD_TESTS` — defaults to `ON` when top-level, `OFF` when consumed via `add_subdirectory`.
- `WS_CONFIG_DEFAULT_TEST_TIMEOUT` — default CTest timeout (`5` s default; `15` s in sanitizer presets).
- `WS_ERROR_SOURCE_DIR` — optional cache path override to locate `ws-error-cpp23` if not already defined as a CMake target (otherwise checks `$ENV{WS_ROOT}/ws-libs/ws-error-cpp23`, then `../ws-error-cpp23`).

## Presets

Presets in `CMakePresets.json`: `debug`, `release`, `asan`, `tsan`, `clang-debug`.
