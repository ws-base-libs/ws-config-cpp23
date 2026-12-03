#pragma once

#include <ws/error/error.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace ws::core::config {

enum class ConfigErrorCode : std::uint8_t {
  FileNotFound,
  ParseError,
  InvalidSchema,
  UnknownKey,
  NotWhitelisted,
  TypeMismatch,
  ValidationFailed,
  IoError,
  MissingRequired,
  EnumViolation,
};

using ConfigError = ws::Error<ConfigErrorCode>;

template <typename T>
using ConfigResult = ws::Result<T, ConfigErrorCode>;

[[nodiscard]] constexpr std::string_view to_string(ConfigErrorCode code) noexcept {
  switch (code) {
    case ConfigErrorCode::FileNotFound:
      return "FileNotFound";
    case ConfigErrorCode::ParseError:
      return "ParseError";
    case ConfigErrorCode::InvalidSchema:
      return "InvalidSchema";
    case ConfigErrorCode::UnknownKey:
      return "UnknownKey";
    case ConfigErrorCode::NotWhitelisted:
      return "NotWhitelisted";
    case ConfigErrorCode::TypeMismatch:
      return "TypeMismatch";
    case ConfigErrorCode::ValidationFailed:
      return "ValidationFailed";
    case ConfigErrorCode::IoError:
      return "IoError";
    case ConfigErrorCode::MissingRequired:
      return "MissingRequired";
    case ConfigErrorCode::EnumViolation:
      return "EnumViolation";
  }
  return "Unknown";
}

[[nodiscard]] inline std::string format_config_error(const ConfigError& error) {
  return ws::format_error(error, [](ConfigErrorCode code) { return to_string(code); });
}

}  // namespace ws::core::config

namespace ws {

using core::config::ConfigError;
using core::config::ConfigErrorCode;
using core::config::ConfigResult;
using core::config::format_config_error;
using core::config::to_string;

}  // namespace ws
