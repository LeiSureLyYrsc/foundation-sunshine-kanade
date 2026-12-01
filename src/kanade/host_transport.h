#pragma once

#ifdef _WIN32
#include <cstdint>
#include <optional>
#include <string>
#include <nlohmann/json.hpp>

namespace kanade::host_connector::win {
  // Owned exclusively by the serialized host connector operations.
  class HostTransport {
  public:
    HostTransport() = default;
    ~HostTransport();
    HostTransport(const HostTransport &) = delete;
    HostTransport &operator=(const HostTransport &) = delete;

    void start(const std::string &session, const std::string &run, const std::string &local,
               const std::string &peer, const std::string &seed, const std::string &peer_key);
    std::optional<nlohmann::json> poll();
    void authorize(std::uint64_t deadline_ms);
    void renew(std::uint64_t deadline_ms);
    void stop() noexcept;

  private:
    enum class Stage { unused, prepared, channel, authorize, ready, live, closed };
    void send(const std::string &message);
    void command(const char *type, std::uint64_t deadline);
    std::uint64_t handle_ = 0;
    Stage stage_ = Stage::unused;
    std::string session_, run_;
    std::uint64_t phase_until_ = 0, lease_until_ = 0;
  };
}
#endif
