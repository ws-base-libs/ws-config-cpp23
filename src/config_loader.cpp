#include <ws/config/config_loader.h>

#include <cctype>
#include <cmath>
#include <exception>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <system_error>

namespace ws::core::config {
namespace {

[[nodiscard]] std::string_view json_type_name(const nlohmann::json& value) noexcept {
  if (value.is_null()) {
    return "null";
  }
  if (value.is_boolean()) {
    return "bool";
  }
  if (value.is_number_integer()) {
    return "int";
  }
  if (value.is_number_float()) {
    return "double";
  }
  if (value.is_string()) {
    return "string";
  }
  if (value.is_array()) {
    return "array";
  }
  if (value.is_object()) {
    return "object";
  }
  return "unknown";
}

[[nodiscard]] bool is_valid_key_syntax(std::string_view key) noexcept {
  if (key.empty() || key.front() == '.' || key.back() == '.') {
    return false;
  }
  bool prev_dot = false;
  for (const unsigned char ch : key) {
    if (std::isspace(ch) != 0) {
      return false;
    }
    if (ch == '.') {
      if (prev_dot) {
        return false;
      }
      prev_dot = true;
    } else {
      prev_dot = false;
    }
  }
  return true;
}

[[nodiscard]] bool matches_int(const nlohmann::json& value) noexcept {
  if (!value.is_number_integer()) {
    return false;
  }
  if (const auto* unsigned_val = value.get_ptr<const nlohmann::json::number_unsigned_t*>()) {
    return *unsigned_val <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  }
  return true;
}

[[nodiscard]] bool matches_type(const nlohmann::json& value, ValueType expected) noexcept {
  switch (expected) {
    case ValueType::Bool:
      return value.is_boolean();
    case ValueType::Int:
      return matches_int(value);
    case ValueType::Double:
      if (const auto* float_val = value.get_ptr<const nlohmann::json::number_float_t*>()) {
        return std::isfinite(*float_val);
      }
      return value.is_number_integer();
    case ValueType::String:
      return value.is_string();
    case ValueType::Array:
      return value.is_array();
    case ValueType::Object:
      return value.is_object();
  }
  return false;
}

[[nodiscard]] nlohmann::json normalize_value(const nlohmann::json& value, ValueType expected) {
  if (expected == ValueType::Double) {
    return value.get<double>();
  }
  if (expected == ValueType::Int) {
    return value.get<std::int64_t>();
  }
  return value;
}

[[nodiscard]] ConfigResult<nlohmann::json> validate_field_value(
    const FieldSpec& spec, const nlohmann::json& value, std::string_view source,
    ConfigErrorCode type_error_code, ConfigErrorCode validation_error_code) {
  try {
    if (!matches_type(value, spec.type)) {
      std::string msg = "Type mismatch for key '" + spec.key + "': expected " +
                        std::string(to_string(spec.type)) + ", got " +
                        std::string(json_type_name(value));
      return ws::unexpected_error(type_error_code, std::move(msg), std::string(source));
    }

    nlohmann::json normalized = normalize_value(value, spec.type);

    if (spec.validator) {
      std::optional<std::string> failure;
      try {
        failure = spec.validator(normalized);
      } catch (const std::exception& ex) {
        std::string msg = "Validation failed for key '" + spec.key + "': " + ex.what();
        return ws::unexpected_error(validation_error_code, std::move(msg), std::string(source));
      }
      if (failure.has_value()) {
        std::string msg = "Validation failed for key '" + spec.key + "'";
        if (!failure->empty()) {
          msg += ": " + *failure;
        }
        return ws::unexpected_error(validation_error_code, std::move(msg), std::string(source));
      }
    }

    return normalized;
  } catch (const nlohmann::json::exception& ex) {
    return ws::unexpected_error(validation_error_code,
                                "JSON error while validating key '" + spec.key + "': " + ex.what(),
                                std::string(source));
  } catch (const std::exception& ex) {
    return ws::unexpected_error(
        validation_error_code,
        "Unexpected error while validating key '" + spec.key + "': " + ex.what(),
        std::string(source));
  }
}

struct SchemaIndex {
  std::map<std::string, const FieldSpec*, std::less<>> fields;
  std::set<std::string, std::less<>> prefixes;
};

[[nodiscard]] ConfigResult<SchemaIndex> build_schema_index(const ConfigSchema& schema) {
  SchemaIndex index;

  for (const auto& spec : schema.fields()) {
    if (!is_valid_key_syntax(spec.key)) {
      return ws::unexpected_error(ConfigErrorCode::InvalidSchema,
                                  "Invalid schema key syntax: '" + spec.key + "'", "schema");
    }
    if (index.fields.contains(spec.key)) {
      return ws::unexpected_error(ConfigErrorCode::InvalidSchema,
                                  "Duplicate schema key '" + spec.key + "'", "schema");
    }
    index.fields.emplace(spec.key, &spec);

    std::size_t pos = spec.key.find('.');
    while (pos != std::string::npos) {
      index.prefixes.emplace(spec.key.substr(0, pos));
      pos = spec.key.find('.', pos + 1);
    }
  }

  for (const auto& [key, spec] : index.fields) {
    if (index.prefixes.contains(key)) {
      return ws::unexpected_error(
          ConfigErrorCode::InvalidSchema,
          "Schema key '" + key + "' conflicts with nested keys sharing the same prefix", "schema");
    }
    auto validated =
        validate_field_value(*spec, spec->default_value, "schema", ConfigErrorCode::InvalidSchema,
                             ConfigErrorCode::InvalidSchema);
    if (!validated.has_value()) {
      return std::unexpected(std::move(validated.error()));
    }
  }

  return index;
}

[[nodiscard]] ConfigResult<void> flatten_tier_object(
    const nlohmann::json& node, const std::string& prefix, const SchemaIndex& index,
    std::string_view source, std::map<std::string, nlohmann::json, std::less<>>& out) {
  try {
    for (auto it = node.begin(); it != node.end(); ++it) {
      const std::string& segment = it.key();
      if (segment.empty()) {
        return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                    "Empty key is not allowed in configuration",
                                    std::string(source));
      }
      std::string full_key;
      if (prefix.empty()) {
        full_key = segment;
      } else {
        full_key.reserve(prefix.size() + 1 + segment.size());
        full_key.append(prefix);
        full_key.push_back('.');
        full_key.append(segment);
      }

      if (index.fields.contains(full_key)) {
        if (out.contains(full_key)) {
          return ws::unexpected_error(
              ConfigErrorCode::ParseError,
              "Duplicate resolved configuration key '" + full_key + "' within the same tier",
              std::string(source));
        }
        out.emplace(full_key, it.value());
        continue;
      }

      if (index.prefixes.contains(full_key)) {
        if (!it.value().is_object()) {
          return ws::unexpected_error(ConfigErrorCode::TypeMismatch,
                                      "Type mismatch for key '" + full_key +
                                          "': expected object, got " +
                                          std::string(json_type_name(it.value())),
                                      std::string(source));
        }
        auto sub_result = flatten_tier_object(it.value(), full_key, index, source, out);
        if (!sub_result.has_value()) {
          return sub_result;
        }
        continue;
      }

      return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                  "Unknown configuration key '" + full_key + "'",
                                  std::string(source));
    }
    return {};
  } catch (const nlohmann::json::exception& ex) {
    return ws::unexpected_error(ConfigErrorCode::ParseError,
                                std::string("JSON traversal error: ") + ex.what(),
                                std::string(source));
  }
}

[[nodiscard]] ConfigResult<void> apply_tier(const nlohmann::json& tier_json, ConfigTier tier,
                                            const SchemaIndex& index, std::string_view source,
                                            Config::ValueMap& values, Config::TierMap& tiers) {
  if (!tier_json.is_object()) {
    return ws::unexpected_error(
        ConfigErrorCode::TypeMismatch,
        "Configuration root must be a JSON object, got " + std::string(json_type_name(tier_json)),
        std::string(source));
  }

  std::map<std::string, nlohmann::json, std::less<>> flat;
  auto flatten_res = flatten_tier_object(tier_json, "", index, source, flat);
  if (!flatten_res.has_value()) {
    return flatten_res;
  }

  for (const auto& [key, raw_value] : flat) {
    const auto spec_it = index.fields.find(key);
    if (spec_it == index.fields.end()) {
      return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                  "Unknown configuration key '" + key + "'", std::string(source));
    }
    const FieldSpec& spec = *spec_it->second;

    if (tier == ConfigTier::User && !spec.user_whitelisted) {
      return ws::unexpected_error(
          ConfigErrorCode::NotWhitelisted,
          "Configuration key '" + key + "' is not whitelisted for user overrides",
          std::string(source));
    }

    auto validated = validate_field_value(spec, raw_value, source, ConfigErrorCode::TypeMismatch,
                                          ConfigErrorCode::ValidationFailed);
    if (!validated.has_value()) {
      return std::unexpected(std::move(validated.error()));
    }

    values[key] = std::move(*validated);
    tiers[key] = tier;
  }

  return {};
}

[[nodiscard]] ConfigResult<nlohmann::json> parse_json_string(std::string_view text,
                                                             std::string_view source,
                                                             bool ignore_comments = false) {
  try {
    return nlohmann::json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/true,
                                 ignore_comments);
  } catch (const nlohmann::json::exception& ex) {
    return ws::unexpected_error(ConfigErrorCode::ParseError,
                                std::string("Failed to parse JSON: ") + ex.what(),
                                std::string(source));
  } catch (const std::exception& ex) {
    return ws::unexpected_error(ConfigErrorCode::ParseError,
                                std::string("Unexpected JSON parse error: ") + ex.what(),
                                std::string(source));
  }
}

[[nodiscard]] ConfigResult<std::string> read_file_contents(const std::filesystem::path& path,
                                                           std::string_view source) {
  try {
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    if (ec == std::errc::no_such_file_or_directory || (!ec && !std::filesystem::exists(status))) {
      return ws::unexpected_error(ConfigErrorCode::FileNotFound,
                                  "Configuration file not found: " + path.string(),
                                  std::string(source));
    }
    if (ec) {
      return ws::unexpected_error(
          ConfigErrorCode::IoError,
          "Failed to stat configuration file '" + path.string() + "': " + ec.message(),
          std::string(source));
    }
    if (std::filesystem::is_directory(status)) {
      return ws::unexpected_error(
          ConfigErrorCode::IoError,
          "Failed to read configuration file '" + path.string() + "': path is a directory",
          std::string(source));
    }

    std::ifstream stream(path, std::ios::in | std::ios::binary);
    if (!stream.is_open()) {
      return ws::unexpected_error(ConfigErrorCode::IoError,
                                  "Failed to open configuration file: " + path.string(),
                                  std::string(source));
    }

    std::ostringstream buffer;
    buffer << stream.rdbuf();
    if (stream.bad()) {
      return ws::unexpected_error(ConfigErrorCode::IoError,
                                  "I/O error while reading configuration file: " + path.string(),
                                  std::string(source));
    }
    return buffer.str();
  } catch (const std::exception& ex) {
    return ws::unexpected_error(ConfigErrorCode::IoError,
                                "I/O error while accessing '" + path.string() + "': " + ex.what(),
                                std::string(source));
  }
}

[[nodiscard]] ConfigResult<Config> load_impl(const ConfigSchema& schema,
                                             const std::optional<nlohmann::json>& system_json,
                                             std::string_view system_source,
                                             const std::optional<nlohmann::json>& user_json,
                                             std::string_view user_source) {
  auto index_res = build_schema_index(schema);
  if (!index_res.has_value()) {
    return std::unexpected(std::move(index_res.error()));
  }
  const SchemaIndex& index = *index_res;

  Config::ValueMap values;
  Config::TierMap tiers;

  for (const auto& [key, spec] : index.fields) {
    values.emplace(key, normalize_value(spec->default_value, spec->type));
    tiers.emplace(key, ConfigTier::Default);
  }

  if (system_json.has_value()) {
    auto sys_res =
        apply_tier(*system_json, ConfigTier::System, index, system_source, values, tiers);
    if (!sys_res.has_value()) {
      return std::unexpected(std::move(sys_res.error()));
    }
  }

  if (user_json.has_value()) {
    auto user_res = apply_tier(*user_json, ConfigTier::User, index, user_source, values, tiers);
    if (!user_res.has_value()) {
      return std::unexpected(std::move(user_res.error()));
    }
  }

  return Config(std::move(values), std::move(tiers));
}

[[nodiscard]] ConfigResult<void> validate_config_snapshot(const Config& config,
                                                          const SchemaIndex& index,
                                                          std::string_view source) {
  for (const auto& [key, _] : config.values()) {
    if (!index.fields.contains(key)) {
      return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                  "Unknown configuration key '" + key + "'", std::string(source));
    }
  }

  for (const auto& [key, spec] : index.fields) {
    const auto* value = config.find(key);
    if (value == nullptr) {
      return ws::unexpected_error(ConfigErrorCode::ValidationFailed,
                                  "Missing required schema key '" + key + "' in configuration",
                                  std::string(source));
    }

    auto tier_res = config.tier_of(key);
    const ConfigTier tier = tier_res.has_value() ? *tier_res : ConfigTier::Default;

    if (tier == ConfigTier::User && !spec->user_whitelisted) {
      return ws::unexpected_error(
          ConfigErrorCode::NotWhitelisted,
          "Configuration key '" + key + "' is not whitelisted for user overrides",
          std::string(source));
    }

    auto validated = validate_field_value(*spec, *value, source, ConfigErrorCode::TypeMismatch,
                                          ConfigErrorCode::ValidationFailed);
    if (!validated.has_value()) {
      return std::unexpected(std::move(validated.error()));
    }
  }

  return {};
}

[[nodiscard]] std::string_view schema_type_name(const nlohmann::json& value) noexcept {
  if (value.is_object()) {
    return "object";
  }
  if (value.is_array()) {
    return "array";
  }
  if (value.is_string()) {
    return "string";
  }
  if (value.is_boolean()) {
    return "boolean";
  }
  if (value.is_number_integer()) {
    return "integer";
  }
  if (value.is_number()) {
    return "number";
  }
  if (value.is_null()) {
    return "null";
  }
  return "unknown";
}

[[nodiscard]] bool is_known_schema_type(std::string_view expected) noexcept {
  return expected == "object" || expected == "array" || expected == "string" ||
         expected == "boolean" || expected == "integer" || expected == "number" ||
         expected == "null";
}

[[nodiscard]] bool schema_type_matches(std::string_view expected,
                                       const nlohmann::json& value) noexcept {
  if (expected == "object") {
    return value.is_object();
  }
  if (expected == "array") {
    return value.is_array();
  }
  if (expected == "string") {
    return value.is_string();
  }
  if (expected == "boolean") {
    return value.is_boolean();
  }
  if (expected == "integer") {
    return value.is_number_integer();
  }
  if (expected == "number") {
    return value.is_number();
  }
  if (expected == "null") {
    return value.is_null();
  }
  return false;
}

[[nodiscard]] std::string join_field_path(const std::string& parent, std::string_view child) {
  if (parent.empty()) {
    return std::string(child);
  }
  std::string out;
  out.reserve(parent.size() + 1 + child.size());
  out.append(parent);
  out.push_back('.');
  out.append(child);
  return out;
}

[[nodiscard]] ConfigResult<void> apply_schema_defaults(nlohmann::json& doc,
                                                       const nlohmann::json& schema,
                                                       const std::string& where) {
  if (!doc.is_object() || !schema.is_object()) {
    return {};
  }
  const auto props = schema.find("properties");
  if (props == schema.end()) {
    return {};
  }
  if (!props->is_object()) {
    return ws::unexpected_error(ConfigErrorCode::InvalidSchema, "'properties' must be an object",
                                where);
  }

  for (const auto& [name, sub] : props->items()) {
    const std::string field = join_field_path(where, name);
    if (!sub.is_object()) {
      return ws::unexpected_error(ConfigErrorCode::InvalidSchema,
                                  "schema node must be a JSON object", field);
    }
    if (!doc.contains(name)) {
      if (const auto def = sub.find("default"); def != sub.end()) {
        doc[name] = *def;
      } else if (sub.contains("properties")) {
        nlohmann::json probe = nlohmann::json::object();
        auto probe_res = apply_schema_defaults(probe, sub, field);
        if (!probe_res.has_value()) {
          return probe_res;
        }
        if (!probe.empty()) {
          doc[name] = std::move(probe);
        }
      }
    } else if (doc[name].is_object()) {
      auto sub_res = apply_schema_defaults(doc[name], sub, field);
      if (!sub_res.has_value()) {
        return sub_res;
      }
    }
  }
  return {};
}

[[nodiscard]] ConfigResult<void> validate_schema_node(nlohmann::json& doc,
                                                      const nlohmann::json& schema,
                                                      const std::string& where) {
  if (!schema.is_object()) {
    return ws::unexpected_error(ConfigErrorCode::InvalidSchema, "schema node must be a JSON object",
                                where);
  }

  if (const auto type_it = schema.find("type"); type_it != schema.end()) {
    if (!type_it->is_string()) {
      return ws::unexpected_error(ConfigErrorCode::InvalidSchema, "'type' must be a string", where);
    }
    const auto& expected = type_it->get_ref<const std::string&>();
    if (!is_known_schema_type(expected)) {
      return ws::unexpected_error(ConfigErrorCode::InvalidSchema,
                                  "unknown schema type '" + expected + "'", where);
    }
    if (!schema_type_matches(expected, doc)) {
      return ws::unexpected_error(
          ConfigErrorCode::TypeMismatch,
          "expected " + expected + ", got " + std::string(schema_type_name(doc)), where);
    }
  }

  if (const auto enum_it = schema.find("enum"); enum_it != schema.end()) {
    if (!enum_it->is_array()) {
      return ws::unexpected_error(ConfigErrorCode::InvalidSchema, "'enum' must be an array", where);
    }
    bool allowed = false;
    for (const auto& option : *enum_it) {
      if (option == doc) {
        allowed = true;
        break;
      }
    }
    if (!allowed) {
      return ws::unexpected_error(ConfigErrorCode::EnumViolation,
                                  "value is not one of the permitted options", where);
    }
  }

  if (doc.is_object()) {
    if (const auto req_it = schema.find("required"); req_it != schema.end()) {
      if (!req_it->is_array()) {
        return ws::unexpected_error(ConfigErrorCode::InvalidSchema, "'required' must be an array",
                                    where);
      }
      for (const auto& entry : *req_it) {
        if (!entry.is_string()) {
          return ws::unexpected_error(ConfigErrorCode::InvalidSchema,
                                      "'required' entries must be strings", where);
        }
        const auto& req_name = entry.get_ref<const std::string&>();
        if (!doc.contains(req_name)) {
          return ws::unexpected_error(ConfigErrorCode::MissingRequired, "required field is missing",
                                      join_field_path(where, req_name));
        }
      }
    }

    const auto props = schema.find("properties");
    if (props != schema.end()) {
      if (!props->is_object()) {
        return ws::unexpected_error(ConfigErrorCode::InvalidSchema,
                                    "'properties' must be an object", where);
      }
      if (auto defaults_res = apply_schema_defaults(doc, schema, where);
          !defaults_res.has_value()) {
        return defaults_res;
      }
    }

    const auto additional = schema.find("additionalProperties");
    if (additional != schema.end() && !additional->is_boolean() && !additional->is_object()) {
      return ws::unexpected_error(ConfigErrorCode::InvalidSchema,
                                  "'additionalProperties' must be a boolean or an object", where);
    }

    if (props != schema.end() || additional != schema.end()) {
      for (auto it = doc.begin(); it != doc.end(); ++it) {
        const std::string& name = it.key();
        const std::string field = join_field_path(where, name);
        if (props != schema.end()) {
          if (const auto sub = props->find(name); sub != props->end()) {
            if (auto sub_res = validate_schema_node(it.value(), *sub, field);
                !sub_res.has_value()) {
              return sub_res;
            }
            continue;
          }
        }
        if (additional != schema.end()) {
          if (additional->is_object()) {
            if (auto add_res = validate_schema_node(it.value(), *additional, field);
                !add_res.has_value()) {
              return add_res;
            }
          } else if (additional->is_boolean() && !additional->get<bool>()) {
            return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                        "unknown field '" + field + "'", field);
          }
        }
      }
    }
  }

  if (doc.is_array()) {
    if (const auto items = schema.find("items"); items != schema.end()) {
      if (!items->is_object()) {
        return ws::unexpected_error(ConfigErrorCode::InvalidSchema, "'items' must be a JSON object",
                                    where);
      }
      for (std::size_t idx = 0; idx < doc.size(); ++idx) {
        const std::string elem_path = where + "[" + std::to_string(idx) + "]";
        if (auto elem_res = validate_schema_node(doc[idx], *items, elem_path);
            !elem_res.has_value()) {
          return elem_res;
        }
      }
    }
  }

  return {};
}

}  // namespace

ConfigSchema::ConfigSchema(std::vector<FieldSpec> fields) : fields_(std::move(fields)) {}

ConfigResult<ConfigSchema> ConfigSchema::create(std::vector<FieldSpec> fields) {
  ConfigSchema schema(std::move(fields));
  auto validated = schema.validate();
  if (!validated.has_value()) {
    return std::unexpected(std::move(validated.error()));
  }
  return schema;
}

ConfigSchema& ConfigSchema::add_field(FieldSpec field) {
  fields_.push_back(std::move(field));
  return *this;
}

ConfigResult<void> ConfigSchema::validate() const {
  auto index_res = build_schema_index(*this);
  if (!index_res.has_value()) {
    return std::unexpected(std::move(index_res.error()));
  }
  return {};
}

const FieldSpec* ConfigSchema::find(std::string_view key) const noexcept {
  for (const auto& field : fields_) {
    if (field.key == key) {
      return &field;
    }
  }
  return nullptr;
}

bool ConfigSchema::contains(std::string_view key) const noexcept { return find(key) != nullptr; }

Config::Config(ValueMap values, TierMap tiers)
    : values_(std::move(values)), tiers_(std::move(tiers)) {}

bool Config::contains(std::string_view key) const noexcept { return values_.contains(key); }

const nlohmann::json* Config::find(std::string_view key) const noexcept {
  const auto it = values_.find(key);
  if (it == values_.end()) {
    return nullptr;
  }
  return &it->second;
}

ConfigResult<nlohmann::json> Config::get_raw(std::string_view key) const {
  const auto* val = find(key);
  if (val == nullptr) {
    return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                "Unknown configuration key '" + std::string(key) + "'", "config");
  }
  return *val;
}

ConfigResult<bool> Config::get_bool(std::string_view key) const {
  const auto* val = find(key);
  if (val == nullptr) {
    return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                "Unknown configuration key '" + std::string(key) + "'", "config");
  }
  if (!val->is_boolean()) {
    return ws::unexpected_error(ConfigErrorCode::TypeMismatch,
                                "Type mismatch for key '" + std::string(key) +
                                    "': expected bool, got " + std::string(json_type_name(*val)),
                                "config");
  }
  return val->get<bool>();
}

ConfigResult<std::int64_t> Config::get_int(std::string_view key) const {
  const auto* val = find(key);
  if (val == nullptr) {
    return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                "Unknown configuration key '" + std::string(key) + "'", "config");
  }
  if (!matches_int(*val)) {
    return ws::unexpected_error(ConfigErrorCode::TypeMismatch,
                                "Type mismatch for key '" + std::string(key) +
                                    "': expected int, got " + std::string(json_type_name(*val)),
                                "config");
  }
  return val->get<std::int64_t>();
}

ConfigResult<double> Config::get_double(std::string_view key) const {
  const auto* val = find(key);
  if (val == nullptr) {
    return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                "Unknown configuration key '" + std::string(key) + "'", "config");
  }
  if (!val->is_number()) {
    return ws::unexpected_error(ConfigErrorCode::TypeMismatch,
                                "Type mismatch for key '" + std::string(key) +
                                    "': expected double, got " + std::string(json_type_name(*val)),
                                "config");
  }
  return val->get<double>();
}

ConfigResult<std::string> Config::get_string(std::string_view key) const {
  const auto* val = find(key);
  if (val == nullptr) {
    return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                "Unknown configuration key '" + std::string(key) + "'", "config");
  }
  if (!val->is_string()) {
    return ws::unexpected_error(ConfigErrorCode::TypeMismatch,
                                "Type mismatch for key '" + std::string(key) +
                                    "': expected string, got " + std::string(json_type_name(*val)),
                                "config");
  }
  return val->get<std::string>();
}

ConfigResult<nlohmann::json> Config::get_array(std::string_view key) const {
  const auto* val = find(key);
  if (val == nullptr) {
    return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                "Unknown configuration key '" + std::string(key) + "'", "config");
  }
  if (!val->is_array()) {
    return ws::unexpected_error(ConfigErrorCode::TypeMismatch,
                                "Type mismatch for key '" + std::string(key) +
                                    "': expected array, got " + std::string(json_type_name(*val)),
                                "config");
  }
  return *val;
}

ConfigResult<nlohmann::json> Config::get_object(std::string_view key) const {
  const auto* val = find(key);
  if (val == nullptr) {
    return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                "Unknown configuration key '" + std::string(key) + "'", "config");
  }
  if (!val->is_object()) {
    return ws::unexpected_error(ConfigErrorCode::TypeMismatch,
                                "Type mismatch for key '" + std::string(key) +
                                    "': expected object, got " + std::string(json_type_name(*val)),
                                "config");
  }
  return *val;
}

ConfigResult<ConfigTier> Config::tier_of(std::string_view key) const {
  const auto it = tiers_.find(key);
  if (it == tiers_.end()) {
    return ws::unexpected_error(ConfigErrorCode::UnknownKey,
                                "Unknown configuration key '" + std::string(key) + "'", "config");
  }
  return it->second;
}

nlohmann::json Config::to_json() const {
  nlohmann::json root = nlohmann::json::object();
  for (const auto& [key, value] : values_) {
    nlohmann::json* cursor = &root;
    std::size_t start = 0;
    while (true) {
      const std::size_t dot = key.find('.', start);
      if (dot == std::string::npos) {
        (*cursor)[key.substr(start)] = value;
        break;
      }
      const std::string segment = key.substr(start, dot - start);
      auto& child = (*cursor)[segment];
      if (!child.is_object()) {
        child = nlohmann::json::object();
      }
      cursor = &child;
      start = dot + 1;
    }
  }
  return root;
}

ConfigResult<Config> load_from_json(const ConfigSchema& schema,
                                    const std::optional<nlohmann::json>& system_json,
                                    const std::optional<nlohmann::json>& user_json) {
  return load_impl(schema, system_json, "tier2:system", user_json, "tier3:user");
}

ConfigResult<Config> load_from_strings(const ConfigSchema& schema,
                                       std::optional<std::string_view> system_json,
                                       std::optional<std::string_view> user_json) {
  std::optional<nlohmann::json> parsed_system;
  if (system_json.has_value()) {
    auto res = parse_json_string(*system_json, "tier2:system");
    if (!res.has_value()) {
      return std::unexpected(std::move(res.error()));
    }
    parsed_system = std::move(*res);
  }

  std::optional<nlohmann::json> parsed_user;
  if (user_json.has_value()) {
    auto res = parse_json_string(*user_json, "tier3:user");
    if (!res.has_value()) {
      return std::unexpected(std::move(res.error()));
    }
    parsed_user = std::move(*res);
  }

  return load_impl(schema, parsed_system, "tier2:system", parsed_user, "tier3:user");
}

ConfigResult<Config> load_from_files(const ConfigSchema& schema,
                                     const std::optional<std::filesystem::path>& system_path,
                                     const std::optional<std::filesystem::path>& user_path) {
  std::optional<nlohmann::json> parsed_system;
  std::string system_source = "tier2:system";
  if (system_path.has_value()) {
    system_source = "tier2:" + system_path->string();
    auto raw = read_file_contents(*system_path, system_source);
    if (!raw.has_value()) {
      return std::unexpected(std::move(raw.error()));
    }
    auto parsed = parse_json_string(*raw, system_source);
    if (!parsed.has_value()) {
      return std::unexpected(std::move(parsed.error()));
    }
    parsed_system = std::move(*parsed);
  }

  std::optional<nlohmann::json> parsed_user;
  std::string user_source = "tier3:user";
  if (user_path.has_value()) {
    user_source = "tier3:" + user_path->string();
    auto raw = read_file_contents(*user_path, user_source);
    if (!raw.has_value()) {
      return std::unexpected(std::move(raw.error()));
    }
    auto parsed = parse_json_string(*raw, user_source);
    if (!parsed.has_value()) {
      return std::unexpected(std::move(parsed.error()));
    }
    parsed_user = std::move(*parsed);
  }

  return load_impl(schema, parsed_system, system_source, parsed_user, user_source);
}

ConfigResult<ConfigDiff> diff_configs(const Config& current, const Config& next,
                                      const ConfigSchema& schema) {
  auto index_res = build_schema_index(schema);
  if (!index_res.has_value()) {
    return std::unexpected(std::move(index_res.error()));
  }
  const SchemaIndex& index = *index_res;

  auto current_check = validate_config_snapshot(current, index, "diff:current");
  if (!current_check.has_value()) {
    return std::unexpected(std::move(current_check.error()));
  }
  auto next_check = validate_config_snapshot(next, index, "diff:next");
  if (!next_check.has_value()) {
    return std::unexpected(std::move(next_check.error()));
  }

  ConfigDiff diff;
  for (const auto& [key, spec] : index.fields) {
    const nlohmann::json prev_val = normalize_value(*current.find(key), spec->type);
    const nlohmann::json next_val = normalize_value(*next.find(key), spec->type);
    if (prev_val == next_val) {
      continue;
    }

    const auto prev_tier_res = current.tier_of(key);
    const auto next_tier_res = next.tier_of(key);
    FieldChange change{
        .key = key,
        .previous_value = prev_val,
        .new_value = next_val,
        .previous_tier = prev_tier_res.has_value() ? *prev_tier_res : ConfigTier::Default,
        .new_tier = next_tier_res.has_value() ? *next_tier_res : ConfigTier::Default,
        .requires_restart = spec->requires_restart,
    };

    if (spec->requires_restart) {
      diff.restart_required.push_back(std::move(change));
    } else {
      diff.hot_updates.push_back(std::move(change));
    }
  }

  return diff;
}

ConfigResult<ReloadResult> reload_from_json(const Config& current, const ConfigSchema& schema,
                                            const std::optional<nlohmann::json>& system_json,
                                            const std::optional<nlohmann::json>& user_json) {
  auto next = load_from_json(schema, system_json, user_json);
  if (!next.has_value()) {
    return std::unexpected(std::move(next.error()));
  }
  auto diff = diff_configs(current, *next, schema);
  if (!diff.has_value()) {
    return std::unexpected(std::move(diff.error()));
  }
  return ReloadResult{.config = std::move(*next), .diff = std::move(*diff)};
}

ConfigResult<ReloadResult> reload_from_strings(const Config& current, const ConfigSchema& schema,
                                               std::optional<std::string_view> system_json,
                                               std::optional<std::string_view> user_json) {
  auto next = load_from_strings(schema, system_json, user_json);
  if (!next.has_value()) {
    return std::unexpected(std::move(next.error()));
  }
  auto diff = diff_configs(current, *next, schema);
  if (!diff.has_value()) {
    return std::unexpected(std::move(diff.error()));
  }
  return ReloadResult{.config = std::move(*next), .diff = std::move(*diff)};
}

ConfigResult<ReloadResult> reload_from_files(
    const Config& current, const ConfigSchema& schema,
    const std::optional<std::filesystem::path>& system_path,
    const std::optional<std::filesystem::path>& user_path) {
  auto next = load_from_files(schema, system_path, user_path);
  if (!next.has_value()) {
    return std::unexpected(std::move(next.error()));
  }
  auto diff = diff_configs(current, *next, schema);
  if (!diff.has_value()) {
    return std::unexpected(std::move(diff.error()));
  }
  return ReloadResult{.config = std::move(*next), .diff = std::move(*diff)};
}

ConfigResult<nlohmann::json> load_json(const std::filesystem::path& path) {
  const std::string source = path.string();
  auto raw = read_file_contents(path, source);
  if (!raw.has_value()) {
    return std::unexpected(std::move(raw.error()));
  }
  return parse_json_string(*raw, source, /*ignore_comments=*/true);
}

nlohmann::json deep_merge(const nlohmann::json& base, const nlohmann::json& override_doc) {
  if (!base.is_object() || !override_doc.is_object()) {
    return override_doc;
  }
  nlohmann::json merged = base;
  for (const auto& [key, value] : override_doc.items()) {
    if (auto it = merged.find(key); it != merged.end() && it->is_object() && value.is_object()) {
      *it = deep_merge(*it, value);
    } else {
      merged[key] = value;
    }
  }
  return merged;
}

ConfigResult<void> validate_json_schema(nlohmann::json& doc, const nlohmann::json& schema) {
  try {
    nlohmann::json working = doc;
    auto res = validate_schema_node(working, schema, "");
    if (!res.has_value()) {
      return res;
    }
    doc = std::move(working);
    return {};
  } catch (const nlohmann::json::exception& ex) {
    return ws::unexpected_error(ConfigErrorCode::InvalidSchema,
                                std::string("JSON schema validation error: ") + ex.what(), "");
  } catch (const std::exception& ex) {
    return ws::unexpected_error(
        ConfigErrorCode::InvalidSchema,
        std::string("Unexpected error during schema validation: ") + ex.what(), "");
  }
}

}  // namespace ws::core::config
