#include "host_transport.h"

#ifdef _WIN32
#include <windows.h>
#include <kanade_transport.h>

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace kanade::host_connector::win {
  namespace {
    using json = nlohmann::json;
    constexpr std::uint32_t max_payload = 8192;
    constexpr std::uint64_t handshake_budget = 20000, ready_budget = 4000, max_lease = 90000;

    void require(bool ok, const char *reason) {
      if (!ok) throw std::runtime_error(reason);
    }

    bool uuid(std::string_view text) {
      if (text.size() != 36 || text[14] != '4' || std::string_view("89ab").find(text[19]) == std::string_view::npos) return false;
      for (size_t i = 0; i < text.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
          if (text[i] != '-') return false;
        } else if (std::string_view("0123456789abcdef").find(text[i]) == std::string_view::npos) return false;
      }
      return true;
    }

    bool base64_32(std::string_view text) {
      constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      if (text.size() != 44 || text.back() != '=') return false;
      for (size_t i = 0; i < 43; ++i) {
        const auto index = alphabet.find(text[i]);
        if (index == alphabet.npos || (i == 42 && index % 4)) return false;
      }
      return true;
    }

    bool endpoint(std::string_view text) {
      const auto take = [&text](char separator, unsigned bound, unsigned &dest) {
        const size_t n = separator ? text.find(separator) : text.size();
        if (!n || n > 5 || (n > 1 && text.front() == '0')) return false;
        dest = 0;
        for (const char c : text.substr(0, n)) {
          if (c < '0' || c > '9') return false;
          dest = dest * 10 + (c - '0');
        }
        text.remove_prefix(n + (separator ? 1 : 0));
        return dest <= bound;
      };
      unsigned a, b, c, d, port;
      return take('.', 255, a) && take('.', 255, b) && take('.', 255, c) && take(':', 255, d) &&
             take(0, 65535, port) && (a || b || c || d) && !(a >= 224 && a <= 239) && port && port != 47990 && port != 48001;
    }

    json envelope(const std::string &session, const std::string &run, const char *type) {
      return {{"version", 1}, {"session_id", session}, {"run_id", run}, {"type", type}};
    }
  }

  HostTransport::~HostTransport() { stop(); }

  void HostTransport::send(const std::string &message) {
    require(handle_ && !message.empty() && message.size() <= max_payload &&
              kanade_transport_send(handle_, reinterpret_cast<const std::uint8_t *>(message.data()),
                                    static_cast<std::uint32_t>(message.size())) == 0,
            "transport_send_failed");
  }

  void HostTransport::start(const std::string &session, const std::string &run, const std::string &local,
                            const std::string &peer, const std::string &seed, const std::string &peer_key) {
    require(stage_ == Stage::unused && uuid(session) && uuid(run) && endpoint(local) && endpoint(peer) &&
              base64_32(seed) && base64_32(peer_key), "transport_start_invalid");
    require(kanade_transport_abi() == 1, "transport_abi_mismatch");
    session_ = session;
    run_ = run;
    auto start = envelope(session_, run_, "start");
    start["role"] = "host";
    start["local"] = local;
    start["peer"] = peer;
    start["peer_key"] = peer_key;
    auto bytes = start.dump();
    struct Erase {
      std::string &bytes;
      ~Erase() { SecureZeroMemory(bytes.data(), bytes.size()); }
    } erase {bytes};
    // Append only the validated base64 seed, avoiding a second copy in the DOM.
    bytes.reserve(bytes.size() + 80);
    bytes.pop_back();
    bytes += ",\"local_seed\":\"";
    bytes += seed;
    bytes += "\"}";
    handle_ = kanade_transport_open();
    require(handle_ != 0, "transport_open_failed");
    try {
      send(bytes);
      stage_ = Stage::prepared;
      phase_until_ = GetTickCount64() + handshake_budget;
    } catch (...) {
      stop();
      throw;
    }
  }

  std::optional<json> HostTransport::poll() {
    if (!handle_) return std::nullopt;
    const auto now = GetTickCount64();
    require((stage_ == Stage::live || now < phase_until_) && (!lease_until_ || now < lease_until_), "transport_timeout");
    std::array<std::uint8_t, max_payload> buffer;
    const auto size = kanade_transport_poll(handle_, buffer.data(), max_payload);
    require(size >= 0 && static_cast<std::uint32_t>(size) <= max_payload, "transport_poll_failed");
    if (!size) return std::nullopt;

    const std::string_view raw(reinterpret_cast<const char *>(buffer.data()), size);
    require(raw.find('\0') == raw.npos && !raw.starts_with("\xef\xbb\xbf"), "transport_protocol");
    std::vector<std::string> keys;
    const auto inspect = [&](int depth, json::parse_event_t event, json &value) {
      require(event != json::parse_event_t::array_start && !(depth && event == json::parse_event_t::object_start),
              "transport_protocol");
      if (event == json::parse_event_t::key) {
        const auto &key = value.get_ref<const std::string &>();
        require(keys.size() < 5 && std::find(keys.begin(), keys.end(), key) == keys.end(), "transport_protocol");
        keys.push_back(key);
      }
      return true;
    };
    auto message = json::parse(raw.begin(), raw.end(), inspect, false);
    require(message.is_object() && message.contains("version") && message["version"].is_number_integer() &&
              message["version"] == 1 && message.contains("session_id") && message["session_id"] == session_ &&
              message.contains("run_id") && message["run_id"] == run_ && message.contains("type") && message["type"].is_string(),
            "transport_protocol");
    const auto &type = message["type"].get_ref<const std::string &>();
    if (type == "prepared" && stage_ == Stage::prepared && message.size() == 4) {
      stage_ = Stage::channel;
    } else if (type == "channel" && stage_ == Stage::channel && message.size() == 5 && message.contains("exporter") &&
               message["exporter"].is_string() && base64_32(message["exporter"].get_ref<const std::string &>())) {
      stage_ = Stage::authorize;
      phase_until_ = now + handshake_budget;
    } else if (type == "ready" && stage_ == Stage::ready && message.size() == 4) {
      stage_ = Stage::live;
    } else {
      throw std::runtime_error("transport_protocol");
    }
    return message;
  }

  void HostTransport::command(const char *type, std::uint64_t deadline) {
    const auto now = GetTickCount64();
    require(deadline > now && deadline - now <= max_lease &&
              (!lease_until_ || (now < lease_until_ && deadline > lease_until_)), "transport_deadline_invalid");
    auto message = envelope(session_, run_, type);
    message["deadline_ms"] = deadline;
    send(message.dump());
    lease_until_ = deadline;
  }

  void HostTransport::authorize(std::uint64_t deadline) {
    require(stage_ == Stage::authorize && GetTickCount64() < phase_until_, "transport_authorize_invalid");
    command("authorize", deadline);
    stage_ = Stage::ready;
    phase_until_ = GetTickCount64() + ready_budget;
  }

  void HostTransport::renew(std::uint64_t deadline) {
    require(stage_ == Stage::live, "transport_renew_invalid");
    command("renew", deadline);
  }

  void HostTransport::stop() noexcept {
    stage_ = Stage::closed;
    if (const auto handle = std::exchange(handle_, 0)) kanade_transport_close(handle);
  }
}
#endif
