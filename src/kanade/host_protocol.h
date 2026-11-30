#pragma once

#include <algorithm>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace kanade::host_connector::protocol {
  using nlohmann::json;

  inline std::optional<std::uint64_t> code_version(const json &body) {
    if (!body.is_object()) return std::nullopt;
    const auto it = body.find("code_version");
    if (it == body.end() || !it->is_number_integer()) return std::nullopt;
    if (!it->is_number_unsigned() && it->get<std::int64_t>() <= 0) return std::nullopt;
    const auto version = it->get<std::uint64_t>();
    if (!version || version > std::numeric_limits<std::int64_t>::max()) return std::nullopt;
    return version;
  }

  struct HostCode {
    std::string plaintext;
    std::optional<std::uint64_t> version;

    void observe(const json &heartbeat) {
      if (!version || version != code_version(heartbeat)) *this = {};
    }

    bool visible(bool online) const { return online && version && !plaintext.empty(); }
  };

  inline bool segment(std::string_view s, std::size_t max = 64) {
    return !s.empty() && s.size() <= max && std::ranges::all_of(s, [](unsigned char c) {
      return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
    });
  }

  inline std::string grant_message(std::string_view code, std::string_view key) {
    return "kanade.device.grant.v1\n" + std::string(code) + '\n' + std::string(key);
  }

  inline std::string login_message(const std::string &challenge, const std::string &nonce, std::int64_t expires,
                                   const std::string &installation, const std::string &user) {
    return json {{"aud", "kanade"}, {"v", 1}, {"type", "kanade.device.login"}, {"role", "host"},
                 {"challenge_id", challenge}, {"nonce", nonce}, {"expires_at", expires},
                 {"installation_id", installation}, {"user_id", user}}.dump();
  }

  inline std::string decision_message(const std::string &id, const std::string &nonce, std::int64_t expires,
                                      const std::string &installation, const std::string &host, std::string_view decision) {
    return json {{"aud", "kanade"}, {"v", 1}, {"type", "kanade.pair.decision"}, {"request_id", id},
                 {"nonce", nonce}, {"expires_at", expires}, {"decision", decision},
                 {"installation_id", installation}, {"host_id", host}}.dump();
  }
}
