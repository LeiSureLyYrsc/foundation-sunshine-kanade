/**
 * @file src/tray/webui_port.h
 * @brief Parse the configured Core base port and derive its HTTPS management port.
 */
#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string_view>
#include <system_error>

namespace tray_webui_port {
  inline constexpr int https_offset = 1;
  inline constexpr int minimum_base_port = 1019;
  inline constexpr int maximum_base_port = 65514;
  inline constexpr std::uint16_t default_https_port = 47990;

  inline std::optional<std::uint16_t>
  parse_base_port(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r' || value.front() == '\n')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n')) value.remove_suffix(1);
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
      value.remove_prefix(1);
      value.remove_suffix(1);
    }

    int base_port = 0;
    int radix = 10;
    if (value.size() > 2 && value.substr(0, 2) == "0x") {
      value.remove_prefix(2);
      radix = 16;
    }
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), base_port, radix);
    if (error != std::errc {} || end != value.data() + value.size() ||
        base_port < minimum_base_port || base_port > maximum_base_port) {
      return std::nullopt;
    }
    return static_cast<std::uint16_t>(base_port + https_offset);
  }

  inline std::optional<std::uint16_t>
  parse_https_port(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r' || value.front() == '\n')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n')) value.remove_suffix(1);
    unsigned int port = 0;
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), port, 10);
    if (value.empty() || error != std::errc {} || end != value.data() + value.size() ||
        port <= minimum_base_port || port > maximum_base_port + https_offset) {
      return std::nullopt;
    }
    return static_cast<std::uint16_t>(port);
  }

  inline std::uint16_t
  from_config_text(std::string_view config) {
    while (!config.empty()) {
      const auto newline = config.find('\n');
      auto line = config.substr(0, newline);
      const auto comment = line.find('#');
      if (comment != std::string_view::npos) line = line.substr(0, comment);
      const auto separator = line.find('=');
      if (separator != std::string_view::npos) {
        auto key = line.substr(0, separator);
        while (!key.empty() && (key.front() == ' ' || key.front() == '\t' || key.front() == '\r')) key.remove_prefix(1);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t' || key.back() == '\r')) key.remove_suffix(1);
        if (key == "port") {
          if (const auto parsed = parse_base_port(line.substr(separator + 1))) return *parsed;
          return default_https_port;
        }
      }
      if (newline == std::string_view::npos) break;
      config.remove_prefix(newline + 1);
    }
    return default_https_port;
  }
}  // namespace tray_webui_port
