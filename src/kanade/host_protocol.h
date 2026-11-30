#pragma once

#include <algorithm>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace kanade::host_connector::protocol {
  using nlohmann::json;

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
