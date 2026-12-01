#pragma once
#include "host_windows.h"
#include <functional>
#include <memory>

namespace kanade::host_connector {
  // Owned by one connector generation. Never persists the ticket, exporter or seed.
  class HostSessionWorker {
  public:
    using json = nlohmann::json;
    using Request = std::function<json(win::Endpoint, const json &, const std::string &)>;
    struct IO {
      Request request;
      std::function<std::string()> local_endpoint;
      std::function<std::uint64_t()> clock;
      std::function<void(const std::string &, const std::string &, const std::string &, const std::string &)> start;
      std::function<std::optional<json>()> poll;
      std::function<std::string(const std::string &)> sign;
      std::function<void(std::uint64_t)> authorize, renew;
      std::function<void()> stop;
    };
    HostSessionWorker(IO io, std::string installation, std::string host, std::string app_version);
    ~HostSessionWorker();
    void tick();
    void cancel(bool notify_server);
    bool busy() const { return !sid.empty(); }
    bool ready() const { return stage == Stage::live; }
  private:
    enum class Stage { idle, peer, channel, activation, ready_frame, live } stage = Stage::idle;
    std::string own, host_id, version, sid, last_attempt, grant, client, ticket, local;
    std::int64_t host_kv = 0, client_kv = 0;
    std::uint64_t deadline = 0, next_check = 0, next_renew = 0, sent_deadline = 0;
    IO io;
    void step();
    void check_scope(const json &snapshot) const;
    void observe_lease(const json &reply, std::uint64_t started);
    void check_activation(const json &reply);
  };
}
