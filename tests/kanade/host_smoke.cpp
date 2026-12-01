#include "src/config.h"
#include "src/kanade/host_connector.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>

namespace connector = kanade::host_connector;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {
  std::mutex config_lock;
  config::kanade_config_t settings;

  void check(bool result, const char *where) {
    if (!result) throw where;
  }

  template<class Predicate>
  json wait_status(Predicate predicate, const char *where) {
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (std::chrono::steady_clock::now() < deadline) {
      auto snapshot = connector::status();
      if (predicate(snapshot)) return snapshot;
      std::this_thread::sleep_for(20ms);
    }
    throw where;
  }

  json run(std::string_view name, const json &body = json::object()) {
    for (int n = 0; n < 200; ++n) {
      auto result = connector::action(name, body);
      if (result.value("error", "") != "busy") return result;
      std::this_thread::sleep_for(20ms);
    }
    throw "action remained busy";
  }
}

namespace config {
  // The HTTP-only fixture does not run the HTTPS transport, but the real
  // connector TU also validates Core's native port and encryption policy.
  sunshine_t sunshine {};
  stream_t stream {};
  kanade_config_t get_kanade_config() {
    std::lock_guard lock(config_lock);
    return settings;
  }

  bool is_valid_kanade_service_url(std::string_view url) {
    constexpr auto prefix = std::string_view("http://127.0.0.1:");
    return url.starts_with(prefix) && url.size() > prefix.size() && url.size() <= prefix.size() + 5 &&
           url.substr(prefix.size()).find_first_not_of("0123456789") == std::string_view::npos;
  }
}

int main(int argc, char **argv) {
  if (argc != 3) return 2;
  const std::string origin = argv[1];
  const auto fixture = std::filesystem::path(argv[2]);
  try {
    settings = {true, origin};
    connector::start();
    check(connector::status().at("phase") == "consent_required", "fresh HTTP consent");
    check(!run("authorize").at("ok").get<bool>(), "authorize before consent");
    check(!run("consent-http", {{"origin", origin + "1"}}).at("ok").get<bool>(), "wrong origin consent");
    check(run("consent-http", {{"origin", origin}}).at("phase") == "unbound", "consent");
    const auto grant = run("authorize");
    check(grant.at("phase") == "authorizing" && grant.at("user_code") == "TEST-CODE", "browser authorization code");
    check(!grant.contains("device_code") && !grant.contains("public_key") && !grant.contains("proof"), "grant secret projection");
    check(run("authorize").at("user_code") == grant.at("user_code"), "authorize idempotency");
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (!std::filesystem::exists(fixture / "registered-heartbeat")) {
      check(std::chrono::steady_clock::now() < deadline, "registered heartbeat did not arrive");
      std::this_thread::sleep_for(20ms);
    }
    check(connector::status().at("phase") != "online", "must await successful registered heartbeat");
    std::ofstream(fixture / "heartbeat-release").put('\n');
    const auto online = wait_status([](const auto &j) { return j.at("phase") == "online" && j.at("pending").size() == 1; }, "online after heartbeat");
    check(online.at("device_code") == "CODEFIRST" && online.at("pending")[0].at("label") == "Requester / Test device [0123456789ABCDEF]", "online projection");
    check(online.at("stream_transport_ready") == false, "disconnected pairing must not report transport ready");
    for (const auto *field : {"seed", "installation_id", "user_id", "access_token", "refresh_token", "proof"}) check(!online.contains(field), "secret projection");
    check(!online.at("pending")[0].contains("nonce"), "candidate projection");
    auto approved = run("approve", {{"id", "request-one"}});
    check(approved.at("ok") == true && approved.at("pending").empty(), "approval");
    check(!run("approve", {{"id", "request-one"}}).at("ok").get<bool>(), "repeat approval");
    wait_status([](const auto &j) { return j.at("phase") == "online"; }, "recover from duplicate action");
    std::ofstream(fixture / "admin-rotation").put('\n');
    auto after_admin = run("set-add-password", {{"password", "fixture-password"}});
    check(after_admin.at("ok") == true, "set-add-password after admin rotation must succeed");
    check(!after_admin.contains("device_code") && !connector::status().contains("device_code"), "admin rotation invalidates cached plaintext without rotating again");
    check(run("rotate-code").at("device_code") == "CODEROTATED", "rotation");
    connector::stop();
    connector::start();
    check(connector::status().at("phase") == "consent_required", "restart consent");
    check(run("consent-http", {{"origin", origin}}).at("phase") == "offline", "DPAPI retained identity");
    auto resumed = wait_status([](const auto &j) { return j.at("phase") == "online"; }, "resumed online");
    check(!resumed.contains("device_code") && resumed.at("pending").empty(), "transient data not persisted");
    const auto failed_logout = run("logout");
    check(failed_logout.at("ok") == false && failed_logout.at("signed_in") == true, "temporary failure retains identity");
    const auto logged_out = run("logout");
    check(logged_out.at("phase") == "unbound" && logged_out.at("signed_in") == false, "self logout");
    connector::stop();
    connector::start();
    check(run("consent-http", {{"origin", origin}}).at("phase") == "unbound", "self logout removed DPAPI identity");
    check(run("authorize").at("phase") == "authorizing", "reauthorize after logout");
    wait_status([](const auto &j) { return j.at("phase") == "online"; }, "reauthorized");
    std::ofstream(fixture / "revoke").put('\n');
    wait_status([](const auto &j) { return j.at("phase") == "unbound" && j.at("signed_in") == false; }, "portal revocation");
    {
      std::lock_guard lock(config_lock);
      settings.service_url = "http://127.0.0.1:1";
    }
    connector::settings_changed();
    const auto changed = connector::status();
    check(changed.at("phase") == "consent_required" && changed.at("origin") == "http://127.0.0.1:1" &&
          changed.at("pending").empty() && !changed.contains("device_code"), "origin invalidates consent and session projection");
    check(!run("consent-http", {{"origin", origin}}).at("ok").get<bool>(), "old consent rejected after origin change");
    {
      std::lock_guard lock(config_lock);
      settings.enabled = false;
    }
    connector::settings_changed();
    const auto disabled = connector::status();
    check(disabled.at("phase") == "disabled" && disabled.at("pending").empty() && !disabled.contains("device_code"), "disabled state");
    check(!run("rotate-code").at("ok").get<bool>(), "disabled write");
    connector::stop();
    return 0;
  }
  catch (const char *where) { std::cerr << "Connector smoke failed: " << where << '\n'; }
  catch (...) { std::cerr << "Connector smoke failed: malformed result or runtime error\n"; }
  connector::stop();
  return 1;
}
