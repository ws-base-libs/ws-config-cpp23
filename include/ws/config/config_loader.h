#pragma once

#include <ws/config/config_error.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ws::core::config {

enum class ValueType : std::uint8_t {
  Bool,
  Int,
  Double,
  String,
  Array,
  Object,
};

[[nodiscard]] constexpr std::string_view to_string(ValueType type) noexcept {
  switch (type) {
    case ValueType::Bool:
      return "bool";
    case ValueType::Int:
      return "int";
    case ValueType::Double:
      return "double";
    case ValueType::String:
      return "string";
    case ValueType::Array:
      return "array";
    case ValueType::Object:
      return "object";
  }
  return "unknown";
}

enum class ConfigTier : std::uint8_t {
  Default,
  System,
  User,
};

[[nodiscard]] constexpr std::string_view to_string(ConfigTier tier) noexcept {
  switch (tier) {
    case ConfigTier::Default:
      return "default";
    case ConfigTier::System:
      return "system";
    case ConfigTier::User:
      return "user";
  }
  return "unknown";
}

// Custom value validator. Return std::nullopt when valid, or an error reason when invalid.
using FieldValidator = std::function<std::optional<std::string>(const nlohmann::json&)>;

template <typename Predicate>
[[nodiscard]] FieldValidator make_validator(Predicate&& predicate, std::string failure_reason) {
  return [pred = std::forward<Predicate>(predicate), reason = std::move(failure_reason)](
             const nlohmann::json& value) -> std::optional<std::string> {
    if (pred(value)) {
      return std::nullopt;
    }
    return reason;
  };
}

struct FieldSpec {
  std::string key;
  ValueType type = ValueType::String;
  nlohmann::json default_value;
  bool user_whitelisted = false;
  bool requires_restart = false;
  FieldValidator validator = nullptr;
};

class ConfigSchema {
 public:
  ConfigSchema() = default;
  explicit ConfigSchema(std::vector<FieldSpec> fields);

  [[nodiscard]] static ConfigResult<ConfigSchema> create(std::vector<FieldSpec> fields);

  ConfigSchema& add_field(FieldSpec field);

  [[nodiscard]] ConfigResult<void> validate() const;

  [[nodiscard]] const FieldSpec* find(std::string_view key) const noexcept;
  [[nodiscard]] bool contains(std::string_view key) const noexcept;
  [[nodiscard]] const std::vector<FieldSpec>& fields() const noexcept { return fields_; }
  [[nodiscard]] bool empty() const noexcept { return fields_.empty(); }
  [[nodiscard]] std::size_t size() const noexcept { return fields_.size(); }

 private:
  std::vector<FieldSpec> fields_;
};

class Config {
 public:
  using ValueMap = std::map<std::string, nlohmann::json, std::less<>>;
  using TierMap = std::map<std::string, ConfigTier, std::less<>>;

  Config() = default;
  Config(ValueMap values, TierMap tiers);

  [[nodiscard]] bool contains(std::string_view key) const noexcept;
  [[nodiscard]] std::size_t size() const noexcept { return values_.size(); }
  [[nodiscard]] bool empty() const noexcept { return values_.empty(); }

  [[nodiscard]] const nlohmann::json* find(std::string_view key) const noexcept;

  [[nodiscard]] ConfigResult<nlohmann::json> get_raw(std::string_view key) const;
  [[nodiscard]] ConfigResult<bool> get_bool(std::string_view key) const;
  [[nodiscard]] ConfigResult<std::int64_t> get_int(std::string_view key) const;
  [[nodiscard]] ConfigResult<double> get_double(std::string_view key) const;
  [[nodiscard]] ConfigResult<std::string> get_string(std::string_view key) const;
  [[nodiscard]] ConfigResult<nlohmann::json> get_array(std::string_view key) const;
  [[nodiscard]] ConfigResult<nlohmann::json> get_object(std::string_view key) const;
  [[nodiscard]] ConfigResult<ConfigTier> tier_of(std::string_view key) const;

  [[nodiscard]] const ValueMap& values() const noexcept { return values_; }
  [[nodiscard]] const TierMap& tiers() const noexcept { return tiers_; }

  [[nodiscard]] nlohmann::json to_json() const;

  [[nodiscard]] bool operator==(const Config&) const = default;

 private:
  ValueMap values_;
  TierMap tiers_;
};

struct FieldChange {
  std::string key;
  nlohmann::json previous_value;
  nlohmann::json new_value;
  ConfigTier previous_tier = ConfigTier::Default;
  ConfigTier new_tier = ConfigTier::Default;
  bool requires_restart = false;

  [[nodiscard]] bool operator==(const FieldChange&) const = default;
};

struct ConfigDiff {
  std::vector<FieldChange> hot_updates;
  std::vector<FieldChange> restart_required;

  [[nodiscard]] bool empty() const noexcept {
    return hot_updates.empty() && restart_required.empty();
  }
  [[nodiscard]] bool needs_restart() const noexcept { return !restart_required.empty(); }
  [[nodiscard]] std::size_t total_changes() const noexcept {
    return hot_updates.size() + restart_required.size();
  }

  [[nodiscard]] bool operator==(const ConfigDiff&) const = default;
};

struct ReloadResult {
  Config config;
  ConfigDiff diff;

  [[nodiscard]] bool operator==(const ReloadResult&) const = default;
};

[[nodiscard]] ConfigResult<Config> load_from_json(
    const ConfigSchema& schema, const std::optional<nlohmann::json>& system_json = std::nullopt,
    const std::optional<nlohmann::json>& user_json = std::nullopt);

[[nodiscard]] ConfigResult<Config> load_from_strings(
    const ConfigSchema& schema, std::optional<std::string_view> system_json = std::nullopt,
    std::optional<std::string_view> user_json = std::nullopt);

[[nodiscard]] ConfigResult<Config> load_from_files(
    const ConfigSchema& schema,
    const std::optional<std::filesystem::path>& system_path = std::nullopt,
    const std::optional<std::filesystem::path>& user_path = std::nullopt);

[[nodiscard]] ConfigResult<ConfigDiff> diff_configs(const Config& current, const Config& next,
                                                    const ConfigSchema& schema);

[[nodiscard]] ConfigResult<ReloadResult> reload_from_json(
    const Config& current, const ConfigSchema& schema,
    const std::optional<nlohmann::json>& system_json = std::nullopt,
    const std::optional<nlohmann::json>& user_json = std::nullopt);

[[nodiscard]] ConfigResult<ReloadResult> reload_from_strings(
    const Config& current, const ConfigSchema& schema,
    std::optional<std::string_view> system_json = std::nullopt,
    std::optional<std::string_view> user_json = std::nullopt);

[[nodiscard]] ConfigResult<ReloadResult> reload_from_files(
    const Config& current, const ConfigSchema& schema,
    const std::optional<std::filesystem::path>& system_path = std::nullopt,
    const std::optional<std::filesystem::path>& user_path = std::nullopt);

// Low-level exception-free JSON file loading, recursive tree merging, and declarative
// JSON-Schema-vocabulary validation.
[[nodiscard]] ConfigResult<nlohmann::json> load_json(const std::filesystem::path& path);

[[nodiscard]] nlohmann::json deep_merge(const nlohmann::json& base,
                                        const nlohmann::json& override_doc);

[[nodiscard]] ConfigResult<void> validate_json_schema(nlohmann::json& doc,
                                                      const nlohmann::json& schema);

}  // namespace ws::core::config

namespace ws {

using core::config::Config;
using core::config::ConfigDiff;
using core::config::ConfigSchema;
using core::config::ConfigTier;
using core::config::deep_merge;
using core::config::diff_configs;
using core::config::FieldChange;
using core::config::FieldSpec;
using core::config::FieldValidator;
using core::config::load_from_files;
using core::config::load_from_json;
using core::config::load_from_strings;
using core::config::load_json;
using core::config::make_validator;
using core::config::reload_from_files;
using core::config::reload_from_json;
using core::config::reload_from_strings;
using core::config::ReloadResult;
using core::config::to_string;
using core::config::validate_json_schema;
using core::config::ValueType;

}  // namespace ws
