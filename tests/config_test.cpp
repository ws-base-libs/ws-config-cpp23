#include <ws/config/config_error.h>
#include <ws/config/config_loader.h>

#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using ws::Config;
using ws::ConfigDiff;
using ws::ConfigError;
using ws::ConfigErrorCode;
using ws::ConfigSchema;
using ws::ConfigTier;
using ws::FieldSpec;
using ws::ValueType;

[[nodiscard]] std::string_view error_message(const ConfigError& error) noexcept {
  if (error.message.has_value()) {
    return *error.message;
  }
  return {};
}

[[nodiscard]] std::string_view error_source(const ConfigError& error) noexcept {
  if (error.source.has_value()) {
    return *error.source;
  }
  return {};
}

struct ScopedTempDir {
  std::filesystem::path path;

  ScopedTempDir() {
    static std::atomic<std::uint64_t> counter{0};
    const auto id = counter.fetch_add(1, std::memory_order_relaxed);
    path = std::filesystem::temp_directory_path() / ("ws-config-cpp23-test-" + std::to_string(id));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path);
  }

  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }

  ScopedTempDir(const ScopedTempDir&) = delete;
  ScopedTempDir& operator=(const ScopedTempDir&) = delete;

  [[nodiscard]] std::filesystem::path write_file(std::string_view name,
                                                 std::string_view contents) const {
    const auto file_path = path / name;
    std::ofstream out(file_path, std::ios::out | std::ios::binary | std::ios::trunc);
    out << contents;
    out.flush();
    return file_path;
  }
};

[[nodiscard]] ConfigSchema make_standard_schema() {
  auto schema = ConfigSchema::create({
      FieldSpec{
          .key = "transport.host",
          .type = ValueType::String,
          .default_value = "127.0.0.1",
          .user_whitelisted = false,
          .requires_restart = true,
          .validator = ws::make_validator(
              [](const nlohmann::json& v) { return !v.get<std::string>().empty(); },
              "host must not be empty"),
      },
      FieldSpec{
          .key = "transport.port",
          .type = ValueType::Int,
          .default_value = 8080,
          .user_whitelisted = false,
          .requires_restart = true,
          .validator = [](const nlohmann::json& v) -> std::optional<std::string> {
            const auto port = v.get<std::int64_t>();
            if (port < 1 || port > 65535) {
              return "port must be in range [1, 65535]";
            }
            return std::nullopt;
          },
      },
      FieldSpec{
          .key = "logging.level",
          .type = ValueType::String,
          .default_value = "info",
          .user_whitelisted = true,
          .requires_restart = false,
          .validator = [](const nlohmann::json& v) -> std::optional<std::string> {
            const auto lvl = v.get<std::string>();
            if (lvl != "debug" && lvl != "info" && lvl != "warn" && lvl != "error") {
              return "must be one of debug, info, warn, error";
            }
            return std::nullopt;
          },
      },
      FieldSpec{
          .key = "logging.sample_rate",
          .type = ValueType::Double,
          .default_value = 1.0,
          .user_whitelisted = true,
          .requires_restart = false,
          .validator = [](const nlohmann::json& v) -> std::optional<std::string> {
            const auto rate = v.get<double>();
            if (rate < 0.0 || rate > 1.0) {
              return "sample_rate must be in [0.0, 1.0]";
            }
            return std::nullopt;
          },
      },
      FieldSpec{
          .key = "features.tls_enabled",
          .type = ValueType::Bool,
          .default_value = false,
          .user_whitelisted = true,
          .requires_restart = true,
      },
      FieldSpec{
          .key = "features.tags",
          .type = ValueType::Array,
          .default_value = nlohmann::json::array({"core"}),
          .user_whitelisted = true,
          .requires_restart = false,
      },
      FieldSpec{
          .key = "metadata.labels",
          .type = ValueType::Object,
          .default_value = nlohmann::json::object({{"env", "dev"}}),
          .user_whitelisted = true,
          .requires_restart = false,
      },
  });
  REQUIRE(schema.has_value());
  return std::move(*schema);
}

}  // namespace

TEST_CASE("ConfigErrorCode formatting renders code, message, and source", "[config][error]") {
  CHECK(ws::to_string(ConfigErrorCode::FileNotFound) == "FileNotFound");
  CHECK(ws::to_string(ConfigErrorCode::ParseError) == "ParseError");
  CHECK(ws::to_string(ConfigErrorCode::InvalidSchema) == "InvalidSchema");
  CHECK(ws::to_string(ConfigErrorCode::UnknownKey) == "UnknownKey");
  CHECK(ws::to_string(ConfigErrorCode::NotWhitelisted) == "NotWhitelisted");
  CHECK(ws::to_string(ConfigErrorCode::TypeMismatch) == "TypeMismatch");
  CHECK(ws::to_string(ConfigErrorCode::ValidationFailed) == "ValidationFailed");
  CHECK(ws::to_string(ConfigErrorCode::IoError) == "IoError");

  const ConfigError err =
      ws::make_error(ConfigErrorCode::UnknownKey, "Unknown key 'x'", "tier2:system");
  CHECK(ws::format_config_error(err) == "UnknownKey: Unknown key 'x' [tier2:system]");
}

TEST_CASE("Three-tier precedence resolves defaults < system < user", "[config][precedence]") {
  const auto schema = make_standard_schema();

  const std::string_view system_json = R"json({
    "transport": {
      "host": "0.0.0.0",
      "port": 9090
    },
    "logging": {
      "level": "warn",
      "sample_rate": 0.5
    },
    "features": {
      "tags": ["core", "metrics"]
    },
    "metadata": {
      "labels": {
        "env": "staging",
        "region": "us-west"
      }
    }
  })json";

  const std::string_view user_json = R"json({
    "logging": {
      "level": "debug",
      "sample_rate": 1
    },
    "features": {
      "tls_enabled": true
    }
  })json";

  auto result = ws::load_from_strings(schema, system_json, user_json);
  REQUIRE(result.has_value());
  const Config& cfg = *result;

  CHECK(cfg.size() == 7);
  CHECK(cfg.get_string("transport.host").value() == "0.0.0.0");
  CHECK(cfg.tier_of("transport.host").value() == ConfigTier::System);

  CHECK(cfg.get_int("transport.port").value() == 9090);
  CHECK(cfg.tier_of("transport.port").value() == ConfigTier::System);

  CHECK(cfg.get_string("logging.level").value() == "debug");
  CHECK(cfg.tier_of("logging.level").value() == ConfigTier::User);

  // Integer JSON value for a Double field is accepted and normalized.
  CHECK(cfg.get_double("logging.sample_rate").value() == Catch::Approx(1.0));
  CHECK(cfg.tier_of("logging.sample_rate").value() == ConfigTier::User);

  CHECK(cfg.get_bool("features.tls_enabled").value() == true);
  CHECK(cfg.tier_of("features.tls_enabled").value() == ConfigTier::User);

  CHECK(cfg.get_array("features.tags").value() == nlohmann::json::array({"core", "metrics"}));
  CHECK(cfg.tier_of("features.tags").value() == ConfigTier::System);

  CHECK(cfg.get_object("metadata.labels").value() ==
        nlohmann::json::object({{"env", "staging"}, {"region", "us-west"}}));
  CHECK(cfg.tier_of("metadata.labels").value() == ConfigTier::System);

  // Check defaults-only load keeps Tier 1 provenance.
  auto defaults_only = ws::load_from_strings(schema);
  REQUIRE(defaults_only.has_value());
  CHECK(defaults_only->get_int("transport.port").value() == 8080);
  CHECK(defaults_only->tier_of("transport.port").value() == ConfigTier::Default);
  CHECK(defaults_only->get_bool("features.tls_enabled").value() == false);
  CHECK(defaults_only->tier_of("features.tls_enabled").value() == ConfigTier::Default);

  // Verify nested JSON reconstruction.
  const auto reconstructed = cfg.to_json();
  CHECK(reconstructed["transport"]["port"] == 9090);
  CHECK(reconstructed["logging"]["level"] == "debug");
  CHECK(reconstructed["metadata"]["labels"]["region"] == "us-west");
}

TEST_CASE("Flat dotted keys are supported and duplicate resolved keys fail loud",
          "[config][parsing]") {
  const auto schema = make_standard_schema();

  auto flat_res = ws::load_from_strings(schema, R"json({"transport.port": 443})json");
  REQUIRE(flat_res.has_value());
  CHECK(flat_res->get_int("transport.port").value() == 443);

  auto dup_res = ws::load_from_strings(
      schema, R"json({"transport": {"port": 443}, "transport.port": 8443})json");
  REQUIRE_FALSE(dup_res.has_value());
  CHECK(dup_res.error().code == ConfigErrorCode::ParseError);
  CHECK(error_message(dup_res.error()).find("transport.port") != std::string_view::npos);
}

TEST_CASE("File loading supports three tiers and reports FileNotFound and IoError",
          "[config][files]") {
  const auto schema = make_standard_schema();
  ScopedTempDir tmp;

  const auto sys_file = tmp.write_file("system.json", R"json({
    "transport": { "port": 7000 }
  })json");
  const auto usr_file = tmp.write_file("user.json", R"json({
    "logging": { "level": "error" }
  })json");

  auto ok = ws::load_from_files(schema, sys_file, usr_file);
  REQUIRE(ok.has_value());
  CHECK(ok->get_int("transport.port").value() == 7000);
  CHECK(ok->get_string("logging.level").value() == "error");

  const auto missing_sys = tmp.path / "does_not_exist.json";
  auto missing_res = ws::load_from_files(schema, missing_sys, usr_file);
  REQUIRE_FALSE(missing_res.has_value());
  CHECK(missing_res.error().code == ConfigErrorCode::FileNotFound);
  CHECK(error_message(missing_res.error()).find("does_not_exist.json") != std::string_view::npos);
  CHECK_FALSE(error_source(missing_res.error()).empty());

  const auto missing_usr = tmp.path / "missing_user.json";
  auto missing_usr_res = ws::load_from_files(schema, sys_file, missing_usr);
  REQUIRE_FALSE(missing_usr_res.has_value());
  CHECK(missing_usr_res.error().code == ConfigErrorCode::FileNotFound);
  CHECK(error_message(missing_usr_res.error()).find("missing_user.json") != std::string_view::npos);

  // Passing a directory path fails cleanly with IoError.
  auto dir_res = ws::load_from_files(schema, tmp.path, std::nullopt);
  REQUIRE_FALSE(dir_res.has_value());
  CHECK(dir_res.error().code == ConfigErrorCode::IoError);
}

TEST_CASE("Malformed JSON returns ParseError without throwing exceptions", "[config][parse]") {
  const auto schema = make_standard_schema();
  ScopedTempDir tmp;

  SECTION("malformed system string") {
    auto res = ws::load_from_strings(schema, "{ invalid json", std::nullopt);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::ParseError);
    CHECK_FALSE(error_message(res.error()).empty());
    CHECK(error_source(res.error()) == "tier2:system");
  }

  SECTION("malformed user string") {
    auto res = ws::load_from_strings(schema, "{}", R"({"logging": {"level": )");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::ParseError);
    CHECK(error_source(res.error()) == "tier3:user");
  }

  SECTION("empty string is invalid JSON") {
    auto res = ws::load_from_strings(schema, "", std::nullopt);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::ParseError);
  }

  SECTION("malformed JSON file") {
    const auto bad_file = tmp.write_file("broken.json", "{\"transport\": [1, 2,}");
    auto res = ws::load_from_files(schema, bad_file, std::nullopt);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::ParseError);
    CHECK(error_source(res.error()).find("broken.json") != std::string_view::npos);
  }
}

TEST_CASE("Unknown keys fail loud with exact key name in both Tier 2 and Tier 3",
          "[config][unknown]") {
  const auto schema = make_standard_schema();

  SECTION("unknown top-level key in Tier 2") {
    auto res = ws::load_from_strings(schema, R"json({"mystery": 42})json");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::UnknownKey);
    CHECK(error_message(res.error()).find("mystery") != std::string_view::npos);
  }

  SECTION("unknown nested key under valid prefix in Tier 2") {
    auto res = ws::load_from_strings(schema, R"json({"transport": {"timeout_ms": 500}})json");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::UnknownKey);
    CHECK(error_message(res.error()).find("transport.timeout_ms") != std::string_view::npos);
  }

  SECTION("unknown key in Tier 3") {
    auto res =
        ws::load_from_strings(schema, std::nullopt, R"json({"logging": {"colorized": true}})json");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::UnknownKey);
    CHECK(error_message(res.error()).find("logging.colorized") != std::string_view::npos);
  }
}

TEST_CASE("Tier-3 user override of non-whitelisted key fails with NotWhitelisted",
          "[config][whitelist]") {
  const auto schema = make_standard_schema();

  // Tier 2 is allowed to change non-whitelisted keys.
  auto tier2_ok = ws::load_from_strings(schema, R"json({"transport": {"port": 9001}})json");
  REQUIRE(tier2_ok.has_value());
  CHECK(tier2_ok->get_int("transport.port").value() == 9001);

  // Tier 3 targeting a non-whitelisted key fails loud with NotWhitelisted naming the key.
  auto tier3_rejected =
      ws::load_from_strings(schema, std::nullopt, R"json({"transport": {"port": 9002}})json");
  REQUIRE_FALSE(tier3_rejected.has_value());
  CHECK(tier3_rejected.error().code == ConfigErrorCode::NotWhitelisted);
  CHECK(error_message(tier3_rejected.error()).find("transport.port") != std::string_view::npos);

  // Even if the value has the wrong type, NotWhitelisted is reported before TypeMismatch.
  auto tier3_wrong_type =
      ws::load_from_strings(schema, std::nullopt, R"json({"transport": {"port": "bad"}})json");
  REQUIRE_FALSE(tier3_wrong_type.has_value());
  CHECK(tier3_wrong_type.error().code == ConfigErrorCode::NotWhitelisted);
}

TEST_CASE("Type mismatches fail loud with key name and expected/actual types", "[config][types]") {
  const auto schema = make_standard_schema();

  SECTION("string provided for int field") {
    auto res = ws::load_from_strings(schema, R"json({"transport": {"port": "8080"}})json");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::TypeMismatch);
    CHECK(error_message(res.error()).find("transport.port") != std::string_view::npos);
  }

  SECTION("float provided for int field") {
    auto res = ws::load_from_strings(schema, R"json({"transport": {"port": 8080.5}})json");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::TypeMismatch);
    CHECK(error_message(res.error()).find("transport.port") != std::string_view::npos);
  }

  SECTION("int provided for bool field") {
    auto res =
        ws::load_from_strings(schema, std::nullopt, R"json({"features": {"tls_enabled": 1}})json");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::TypeMismatch);
    CHECK(error_message(res.error()).find("features.tls_enabled") != std::string_view::npos);
  }

  SECTION("bool provided for double field") {
    auto res = ws::load_from_strings(schema, std::nullopt,
                                     R"json({"logging": {"sample_rate": true}})json");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::TypeMismatch);
    CHECK(error_message(res.error()).find("logging.sample_rate") != std::string_view::npos);
  }

  SECTION("null provided for string field") {
    auto res =
        ws::load_from_strings(schema, std::nullopt, R"json({"logging": {"level": null}})json");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::TypeMismatch);
    CHECK(error_message(res.error()).find("logging.level") != std::string_view::npos);
  }
}

TEST_CASE("Structural type mismatches and typed getter errors fail without throwing",
          "[config][types]") {
  const auto schema = make_standard_schema();

  auto array_root = ws::load_from_strings(schema, "[1, 2, 3]");
  REQUIRE_FALSE(array_root.has_value());
  CHECK(array_root.error().code == ConfigErrorCode::TypeMismatch);

  auto scalar_group = ws::load_from_strings(schema, R"json({"transport": 123})json");
  REQUIRE_FALSE(scalar_group.has_value());
  CHECK(scalar_group.error().code == ConfigErrorCode::TypeMismatch);
  CHECK(error_message(scalar_group.error()).find("transport") != std::string_view::npos);

  auto cfg = ws::load_from_strings(schema);
  REQUIRE(cfg.has_value());
  auto wrong = cfg->get_string("transport.port");
  REQUIRE_FALSE(wrong.has_value());
  CHECK(wrong.error().code == ConfigErrorCode::TypeMismatch);

  auto unknown = cfg->get_int("nonexistent.key");
  REQUIRE_FALSE(unknown.has_value());
  CHECK(unknown.error().code == ConfigErrorCode::UnknownKey);
}

TEST_CASE("Custom validators reject out-of-range values with key and reason",
          "[config][validation]") {
  const auto schema = make_standard_schema();

  auto bad_port = ws::load_from_strings(schema, R"json({"transport": {"port": 70000}})json");
  REQUIRE_FALSE(bad_port.has_value());
  CHECK(bad_port.error().code == ConfigErrorCode::ValidationFailed);
  CHECK(error_message(bad_port.error()).find("transport.port") != std::string_view::npos);
  CHECK(error_message(bad_port.error()).find("65535") != std::string_view::npos);

  auto bad_level =
      ws::load_from_strings(schema, std::nullopt, R"json({"logging": {"level": "verbose"}})json");
  REQUIRE_FALSE(bad_level.has_value());
  CHECK(bad_level.error().code == ConfigErrorCode::ValidationFailed);
  CHECK(error_message(bad_level.error()).find("logging.level") != std::string_view::npos);
}

TEST_CASE("Validator throwing std::exception is converted to ValidationFailed",
          "[config][validation]") {
  auto throwing_schema = ConfigSchema::create({
      FieldSpec{
          .key = "x.value",
          .type = ValueType::Int,
          .default_value = 1,
          .user_whitelisted = true,
          .requires_restart = false,
          .validator = [](const nlohmann::json& v) -> std::optional<std::string> {
            if (v.get<std::int64_t>() < 0) {
              throw std::runtime_error("negative forbidden");
            }
            return std::nullopt;
          },
      },
  });
  REQUIRE(throwing_schema.has_value());

  auto res =
      ws::load_from_strings(*throwing_schema, std::nullopt, R"json({"x": {"value": -5}})json");
  REQUIRE_FALSE(res.has_value());
  CHECK(res.error().code == ConfigErrorCode::ValidationFailed);
  CHECK(error_message(res.error()).find("negative forbidden") != std::string_view::npos);
}

TEST_CASE("Invalid schema keys and conflicts are rejected with InvalidSchema", "[config][schema]") {
  auto dup = ConfigSchema::create({
      FieldSpec{.key = "a.b", .type = ValueType::Int, .default_value = 1},
      FieldSpec{.key = "a.b", .type = ValueType::Int, .default_value = 2},
  });
  REQUIRE_FALSE(dup.has_value());
  CHECK(dup.error().code == ConfigErrorCode::InvalidSchema);

  auto conflict = ConfigSchema::create({
      FieldSpec{.key = "a", .type = ValueType::Object, .default_value = nlohmann::json::object()},
      FieldSpec{.key = "a.b", .type = ValueType::Int, .default_value = 2},
  });
  REQUIRE_FALSE(conflict.has_value());
  CHECK(conflict.error().code == ConfigErrorCode::InvalidSchema);
}

TEST_CASE("Malformed schema key syntax is rejected with InvalidSchema", "[config][schema]") {
  for (const std::string bad_key : {"", ".a", "a.", "a..b", "a b"}) {
    auto res = ConfigSchema::create({
        FieldSpec{.key = bad_key, .type = ValueType::Int, .default_value = 1},
    });
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == ConfigErrorCode::InvalidSchema);
  }
}

TEST_CASE("Invalid schema defaults are rejected with InvalidSchema", "[config][schema]") {
  auto wrong_type = ConfigSchema::create({
      FieldSpec{.key = "a.b", .type = ValueType::Int, .default_value = "wrong"},
  });
  REQUIRE_FALSE(wrong_type.has_value());
  CHECK(wrong_type.error().code == ConfigErrorCode::InvalidSchema);

  auto bad_default = ConfigSchema::create({
      FieldSpec{
          .key = "a.b",
          .type = ValueType::Int,
          .default_value = -1,
          .validator =
              ws::make_validator([](const nlohmann::json& v) { return v.get<std::int64_t>() > 0; },
                                 "must be positive"),
      },
  });
  REQUIRE_FALSE(bad_default.has_value());
  CHECK(bad_default.error().code == ConfigErrorCode::InvalidSchema);

  auto nan_default = ConfigSchema::create({
      FieldSpec{
          .key = "a.rate",
          .type = ValueType::Double,
          .default_value = std::numeric_limits<double>::quiet_NaN(),
      },
  });
  REQUIRE_FALSE(nan_default.has_value());
  CHECK(nan_default.error().code == ConfigErrorCode::InvalidSchema);
}

TEST_CASE("Field-level hot-reload diff splits hot_updates and restart_required",
          "[config][diff][reload]") {
  const auto schema = make_standard_schema();

  const std::string_view initial_system = R"json({
    "transport": { "host": "127.0.0.1", "port": 8080 }
  })json";
  const std::string_view initial_user = R"json({
    "logging": { "level": "info", "sample_rate": 1.0 },
    "features": { "tls_enabled": false }
  })json";

  auto initial = ws::load_from_strings(schema, initial_system, initial_user);
  REQUIRE(initial.has_value());

  SECTION("unchanged reload yields empty diff") {
    // sample_rate changes from 1.0 to 1 (equivalent double value), level stays "info".
    auto reloaded = ws::reload_from_strings(*initial, schema, initial_system,
                                            R"json({"logging": {"sample_rate": 1}})json");
    REQUIRE(reloaded.has_value());
    CHECK(reloaded->diff.empty());
    CHECK_FALSE(reloaded->diff.needs_restart());
    CHECK(reloaded->diff.total_changes() == 0);
  }

  SECTION("hot-reloadable changes only") {
    auto reloaded =
        ws::reload_from_strings(*initial, schema, initial_system,
                                R"json({"logging": {"level": "debug", "sample_rate": 0.25}})json");
    REQUIRE(reloaded.has_value());
    CHECK_FALSE(reloaded->diff.needs_restart());
    CHECK(reloaded->diff.restart_required.empty());
    REQUIRE(reloaded->diff.hot_updates.size() == 2);

    // Deterministic sorted key order: logging.level then logging.sample_rate.
    CHECK(reloaded->diff.hot_updates[0].key == "logging.level");
    CHECK(reloaded->diff.hot_updates[0].previous_value == "info");
    CHECK(reloaded->diff.hot_updates[0].new_value == "debug");
    CHECK_FALSE(reloaded->diff.hot_updates[0].requires_restart);

    CHECK(reloaded->diff.hot_updates[1].key == "logging.sample_rate");
    CHECK(reloaded->diff.hot_updates[1].previous_value == Catch::Approx(1.0));
    CHECK(reloaded->diff.hot_updates[1].new_value == Catch::Approx(0.25));
    CHECK_FALSE(reloaded->diff.hot_updates[1].requires_restart);
  }

  SECTION("mixed hot_updates and restart_required changes") {
    const std::string_view updated_system = R"json({
      "transport": { "host": "127.0.0.1", "port": 9443 }
    })json";
    const std::string_view updated_user = R"json({
      "logging": { "level": "warn" },
      "features": { "tls_enabled": true }
    })json";

    auto reloaded = ws::reload_from_strings(*initial, schema, updated_system, updated_user);
    REQUIRE(reloaded.has_value());
    CHECK(reloaded->diff.needs_restart());
    CHECK(reloaded->diff.total_changes() == 3);

    REQUIRE(reloaded->diff.hot_updates.size() == 1);
    CHECK(reloaded->diff.hot_updates[0].key == "logging.level");
    CHECK(reloaded->diff.hot_updates[0].new_value == "warn");

    REQUIRE(reloaded->diff.restart_required.size() == 2);
    CHECK(reloaded->diff.restart_required[0].key == "features.tls_enabled");
    CHECK(reloaded->diff.restart_required[0].previous_value == false);
    CHECK(reloaded->diff.restart_required[0].new_value == true);
    CHECK(reloaded->diff.restart_required[0].requires_restart);

    CHECK(reloaded->diff.restart_required[1].key == "transport.port");
    CHECK(reloaded->diff.restart_required[1].previous_value == 8080);
    CHECK(reloaded->diff.restart_required[1].new_value == 9443);
    CHECK(reloaded->diff.restart_required[1].requires_restart);
  }
}

TEST_CASE("Hot-reload enforces Tier-3 whitelist and file reloads track diffs",
          "[config][diff][reload][whitelist]") {
  const auto schema = make_standard_schema();
  const std::string_view initial_system = R"json({
    "transport": { "host": "127.0.0.1", "port": 8080 }
  })json";

  auto initial = ws::load_from_strings(schema, initial_system, std::nullopt);
  REQUIRE(initial.has_value());

  SECTION("reload_from_strings rejects non-whitelisted Tier-3 override") {
    auto bad_reload = ws::reload_from_strings(
        *initial, schema, initial_system,
        R"json({"transport": {"port": 9999}, "logging": {"level": "debug"}})json");
    REQUIRE_FALSE(bad_reload.has_value());
    CHECK(bad_reload.error().code == ConfigErrorCode::NotWhitelisted);
    CHECK(error_message(bad_reload.error()).find("transport.port") != std::string_view::npos);

    // Original config snapshot remains unmodified.
    CHECK(initial->get_int("transport.port").value() == 8080);
    CHECK(initial->get_string("logging.level").value() == "info");
  }

  SECTION("direct diff_configs enforces whitelist on hand-constructed next snapshot") {
    auto forged_values = initial->values();
    auto forged_tiers = initial->tiers();
    forged_values["transport.port"] = 9999;
    forged_tiers["transport.port"] = ConfigTier::User;
    const Config forged_next(std::move(forged_values), std::move(forged_tiers));

    auto diff_res = ws::diff_configs(*initial, forged_next, schema);
    REQUIRE_FALSE(diff_res.has_value());
    CHECK(diff_res.error().code == ConfigErrorCode::NotWhitelisted);
    CHECK(error_message(diff_res.error()).find("transport.port") != std::string_view::npos);
  }

  SECTION("reload_from_files succeeds and tracks field diffs") {
    ScopedTempDir tmp;
    const auto sys_file = tmp.write_file("system.json", initial_system);
    const auto usr_file = tmp.write_file("user.json", R"json({
      "logging": { "level": "error" },
      "features": { "tags": ["core", "audit"] }
    })json");

    auto file_reload = ws::reload_from_files(*initial, schema, sys_file, usr_file);
    REQUIRE(file_reload.has_value());
    CHECK_FALSE(file_reload->diff.needs_restart());
    REQUIRE(file_reload->diff.hot_updates.size() == 2);
    CHECK(file_reload->diff.hot_updates[0].key == "features.tags");
    CHECK(file_reload->diff.hot_updates[1].key == "logging.level");
  }
}
