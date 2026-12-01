#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace kanade::host_connector::win {

  // Single supervisor owner. Deadlines use the Windows GetTickCount64 clock.
  class HostSidecar {
  public:
    HostSidecar();
    ~HostSidecar();
    HostSidecar(const HostSidecar &) = delete;
    HostSidecar &operator=(const HostSidecar &) = delete;

    void start(const std::string &session_id, const std::string &run_id,
               const std::string &local, const std::string &peer,
               const std::string &local_seed_b64, const std::string &peer_key_b64);
    // No frame yet => nullopt. Terminal failure => stable std::runtime_error.
    std::optional<nlohmann::json> poll();
    void authorize(uint64_t deadline_ms);
    void renew(uint64_t deadline_ms);
    void stop() noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
  };

}  // namespace kanade::host_connector::win
