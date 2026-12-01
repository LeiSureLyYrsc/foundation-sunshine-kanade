#pragma once

#include <array>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace kanade::host_connector::win {
  struct Identity {
    std::array<unsigned char, 32> seed {};
    std::string installation, user, host;
    ~Identity();
  };

  enum class Endpoint { grant, grant_poll, logout, challenge, token, register_host, heartbeat, requests, decision, rotate, password, read_session,
    current_session, accept_session, activate_session, renew_session, close_session, transport_endpoint_get, transport_endpoint_post };
  struct Reply {
    unsigned status;
    nlohmann::json body;
  };
  // Internal, fixed endpoints. before_send rechecks the active settings after
  // WinHTTP initialization but before writing a body or authorization header.
  Reply request(const std::string &origin, Endpoint endpoint, const std::string &id,
                const nlohmann::json &body, const std::string &token, const std::function<void()> &before_send);
  std::optional<Identity> load(const std::string &origin);
  void save(const std::string &origin, const Identity &identity);
  void remove(const std::string &origin, const Identity &identity);
  void generate(Identity &identity);
  std::string computer_label();
  std::string public_key(const Identity &identity);
  std::string sign(const Identity &identity, std::string_view message);
  std::string seed_base64(const Identity &identity);
  std::string random_uuid();
  std::string candidate_endpoint(std::string_view origin);
}
