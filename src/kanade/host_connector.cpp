#include "host_connector.h"
#include "../config.h"

#ifdef _WIN32
  #include "host_protocol.h"
  #include "host_windows.h"
  #include "host_sidecar.h"
  #include "host_session_worker.h"
  #include <windows.h>
  #include <filesystem>
  #include <openssl/crypto.h>
  #include <atomic>
  #include <chrono>
  #include <condition_variable>
  #include <mutex>
  #include <thread>
  #include <vector>
#endif

namespace kanade::host_connector {
  using nlohmann::json;
  namespace {
    json snapshot(const config::kanade_config_t &cfg, bool supported, const char *phase) {
      return {{"ok", true}, {"supported", supported}, {"enabled", cfg.enabled}, {"phase", phase},
              {"origin", cfg.service_url}, {"pending", json::array()}};
    }

    json failed(json out, const char *reason) {
      out["ok"] = false;
      out["error"] = reason;
      return out;
    }

#ifdef _WIN32
    using win::Endpoint;
    using namespace std::chrono_literals;

    std::int64_t now() {
      return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    std::string text(const json &obj, std::string_view key, std::size_t max) {
      if (!obj.is_object()) throw "invalid_response";
      const auto it = obj.find(std::string(key));
      if (it == obj.end() || !it->is_string()) throw "invalid_response";
      const auto &s = it->get_ref<const std::string &>();
      if (s.empty() || s.size() > max) throw "invalid_response";
      return s;
    }

    std::string id(const json &obj, std::string_view key, std::size_t max = 64) {
      auto s = text(obj, key, max);
      if (!protocol::segment(s, max)) throw "invalid_response";
      return s;
    }

    std::int64_t unix_time(const json &j, const char *field) {
      const auto &v = j.at(field);
      if (!v.is_number_integer() || v < 0 || v > 4102444800LL) throw "invalid_response";
      return v.get<std::int64_t>();
    }

    std::string input(const json &body, const char *field, std::size_t max) {
      try {
        if (body.size() == 1) return text(body, field, max);
      }
      catch (...) {}
      throw "invalid_input";
    }

    struct Candidate {
      std::string id, nonce, label, client, requester, fingerprint;
      std::int64_t expiry;
      bool operator==(const Candidate &) const = default;
    };

    class Connector {
      std::atomic<bool> running {false};
      std::atomic<std::uint64_t> revision {0};
      std::mutex lifecycle, operations, published, wait_mutex;
      std::condition_variable wake;
      std::thread worker;

      // Only accessed while holding operations.
      config::kanade_config_t cfg;
      std::uint64_t generation = 0;
      bool http_consent = false;
      bool online = false;
      std::chrono::steady_clock::time_point heartbeat_due {};
      std::string token;
      protocol::HostCode device_code;
      std::string grant_secret, user_code;
      std::int64_t grant_expiry = 0, poll_interval = 0;
      std::chrono::steady_clock::time_point poll_due {};
      bool removing_identity = false;
      std::int64_t token_expiry = 0;
      std::optional<win::Identity> identity;
      std::vector<Candidate> pending;
      std::unique_ptr<win::HostSidecar> sidecar;
      std::unique_ptr<HostSessionWorker> session;
      std::chrono::steady_clock::time_point pending_due {};
      const char *last_error = nullptr;

      // Never wait on network or cryptography to report status.
      json latest;
      std::uint64_t latest_revision = 0;
      std::chrono::steady_clock::time_point latest_code_due {};
      std::vector<Candidate> latest_candidates, displayed_candidates;

      void drop_token() {
        OPENSSL_cleanse(token.data(), token.size());
        token.clear();
        token_expiry = 0;
      }

      void reset() {
        session.reset();
        pending_due = {};
        drop_token();
        clear_grant();
        device_code = {};
        pending.clear();
        identity.reset();
        http_consent = online = false;
        heartbeat_due = {};
        last_error = nullptr;
        removing_identity = false;
      }

      void clear_grant() {
        OPENSSL_cleanse(grant_secret.data(), grant_secret.size());
        grant_secret.clear();
        user_code.clear();
        grant_expiry = 0;
      }

      void forget_identity() {
        removing_identity = true;
        if (sidecar) { sidecar->stop(); sidecar.reset(); }
        drop_token();
        clear_grant();
        device_code = {};
        pending.clear();
        online = false;
        heartbeat_due = {};
        {
          std::lock_guard lock(published);
          displayed_candidates.clear();
        }
        if (identity) win::remove(cfg.service_url, *identity);
        identity.reset();
        removing_identity = false;
      }

      bool cleartext() const { return cfg.service_url.starts_with("http://"); }

      void synchronize() {
        auto current = config::get_kanade_config();
        const auto rev = revision.load();
        if (rev != generation || current.enabled != cfg.enabled || current.service_url != cfg.service_url) {
          reset();
          cfg = std::move(current);
          generation = rev;
        }
      }

      void require_current(bool network = false) const {
        const auto current = config::get_kanade_config();
        if (!running || revision.load() != generation || !current.enabled || current.service_url != cfg.service_url) throw "settings_changed";
        if (network && cleartext() && !http_consent) throw "http_consent_required";
      }

      json view(const char *phase = nullptr) const {
        if (!phase) {
          if (!cfg.enabled) phase = "disabled";
          else if (cleartext() && !http_consent) phase = "consent_required";
          else if (last_error && !identity) phase = "error";
          else if (!identity) phase = "unbound";
          else if (removing_identity) phase = "error";
          else if (identity->installation.empty()) phase = grant_expiry > now() ? "authorizing" : "unbound";
          else phase = online ? "online" : "offline";
        }
        auto out = snapshot(cfg, true, phase);
        out["stream_transport_ready"] = online && session && session->ready() && sidecar;
        out["signed_in"] = identity && !identity->installation.empty() && !removing_identity && cfg.enabled && (!cleartext() || http_consent);
        if (identity && !removing_identity && cfg.enabled && (!cleartext() || http_consent)) {
          if (grant_expiry > now()) {
            out["user_code"] = user_code;
            out["grant_expires_at"] = grant_expiry;
          }
          if (device_code.visible(online)) out["device_code"] = device_code.plaintext;
          for (const auto &c : pending) if (c.expiry > now()) out["pending"].push_back({{"id", c.id}, {"label", c.label}, {"expires_at", c.expiry}});
        }
        if (last_error) out["error"] = last_error;
        return out;
      }

      json publish(const char *phase = nullptr) {
        auto out = view(phase);
        std::lock_guard lock(published);
        if (revision.load() != generation) return out;
        latest = out;
        latest_revision = generation;
        latest_code_due = heartbeat_due;
        latest_candidates = pending;
        return out;
      }

      json call(Endpoint endpoint, const json &body, const std::string &target = {}, bool authenticated = true,
                std::int64_t expires = 0) {
        require_current(true);
        static const std::string no_token;
        auto reply = win::request(cfg.service_url, endpoint, target, body, authenticated ? token : no_token, [this, expires] {
          require_current(true);
          if (expires && expires <= now()) throw "request_changed";
        });
        require_current(true);
        std::string code;
        const auto detail = reply.body.find("detail");
        if (detail != reply.body.end() && detail->is_object()) {
          const auto field = detail->find("code");
          if (field != detail->end() && field->is_string()) code = field->get<std::string>();
        }
        if ((reply.status == 401 && (authenticated || endpoint == Endpoint::token || endpoint == Endpoint::challenge) && code == "installation_revoked") ||
            (reply.status == 404 && endpoint == Endpoint::challenge && code == "installation_not_found")) {
          forget_identity();
          throw "signed_out";
        }
        if ((endpoint == Endpoint::grant || endpoint == Endpoint::grant_poll) && reply.status == 409 && code == "installation_key_in_use") {
          forget_identity();
          throw "authorization_key_in_use";
        }
        if (endpoint == Endpoint::grant_poll && ((reply.status == 401 && code == "proof_invalid") ||
            (reply.status == 403 && code == "grant_denied") || (reply.status == 404 && code == "grant_not_found") ||
            (reply.status == 410 && code == "grant_expired"))) {
          clear_grant();
          throw "authorization_ended";
        }
        if (reply.status == 401 && authenticated) {
          drop_token();
          throw "session_expired";
        }
        if (reply.status < 200 || reply.status >= 300) {
          if (endpoint == Endpoint::decision && (reply.status == 404 || reply.status == 409 || reply.status == 410)) throw "request_changed";
          throw "upstream_rejected";
        }
        return std::move(reply.body);
      }

      void load_identity() {
        if (removing_identity) forget_identity();
        if (!identity) identity = win::load(cfg.service_url);
      }

      void poll_grant() {
        if (grant_secret.empty()) return;
        if (grant_expiry <= now()) {
          clear_grant();
          throw "authorization_expired";
        }
        if (std::chrono::steady_clock::now() < poll_due) return;
        poll_due = std::chrono::steady_clock::now() + std::chrono::seconds(poll_interval);
        const auto pub = win::public_key(*identity);
        const auto reply = call(Endpoint::grant_poll, {{"device_code", grant_secret},
          {"proof", win::sign(*identity, protocol::grant_message(grant_secret, pub))}}, {}, false, grant_expiry);
        const auto state = text(reply, "status", 16);
        if (state == "pending") return;
        if (state != "approved") throw "invalid_response";
        auto approved = *identity;
        approved.installation = id(reply, "installation_id");
        approved.user = id(reply, "user_id");
        require_current();
        win::save(cfg.service_url, approved);
        identity = approved;
        clear_grant();
        publish();
      }

      void authenticate() {
        if (!token.empty() && token_expiry > now() + 15) return;
        drop_token();
        const auto &i = *identity;
        const auto response = call(Endpoint::challenge, {{"installation_id", i.installation}}, {}, false);
        const auto challenge = id(response, "challenge_id");
        const auto nonce = id(response, "nonce", 256);
        const auto expiry = unix_time(response, "expires_at");
        const auto canon = protocol::login_message(challenge, nonce, expiry, i.installation, i.user);
        if (expiry <= now() || expiry > now() + 900 || text(response, "canonical_message", 4096) != canon) throw "invalid_challenge";
        const auto reply = call(Endpoint::token, {{"challenge_id", challenge}, {"proof", win::sign(i, canon)}}, {}, false);
        const auto expires = unix_time(reply, "access_expires_at");
        const auto &installation = reply.at("installation");
        if (expires <= now() || id(installation, "id") != i.installation || id(reply.at("user"), "id") != i.user ||
            id(installation, "owner_id") != i.user || text(installation, "role", 8) != "host" ||
            text(installation, "public_key", 64) != win::public_key(i)) throw "invalid_response";
        token = id(reply, "access_token", 1024);
        token_expiry = expires;
      }

      void save_host(const std::string &host) {
        if (!identity->host.empty()) {
          if (identity->host != host) throw "wrong_host";
          return;
        }
        auto updated = *identity;
        updated.host = host;
        require_current();
        win::save(cfg.service_url, updated);
        identity = updated;
      }

      void heartbeat() {
        auto reply = call(Endpoint::heartbeat, json::object());
        if (id(reply, "installation_id") != identity->installation) throw "wrong_host";
        if (reply.at("host_id").is_null()) {
          if (!identity->host.empty()) throw "wrong_host";
          auto registered = call(Endpoint::register_host, {{"display_name", win::computer_label()}});
          const auto &host = registered.at("host");
          if (id(host, "owner_id") != identity->user) throw "wrong_host";
          save_host(id(host, "id"));
          device_code = {id(registered, "device_code"), protocol::code_version(host)};
          reply = call(Endpoint::heartbeat, json::object());
          if (id(reply, "installation_id") != identity->installation || id(reply, "host_id") != identity->host) throw "wrong_host";
        }
        else {
          save_host(id(reply, "host_id"));
        }
        device_code.observe(reply);
        heartbeat_due = std::chrono::steady_clock::now() + 25s;
      }

      void session_tick() {
        if (cleartext() || !identity || identity->host.empty()) return;
        if (!session) {
          // Control-only editions can still bind, approve devices and publish a
          // heartbeat. Don't consume an offer unless the transport is installed.
          wchar_t module[32768];
          const auto len=GetModuleFileNameW(nullptr,module,32768);
          if (!len || len>=32768 || !std::filesystem::is_regular_file(std::filesystem::path(module).parent_path()/L"kanade-sidecar.exe")) return;
          HostSessionWorker::IO io;
          io.request=[this](Endpoint endpoint,const json &body,const std::string &sid){ return call(endpoint,body,sid); };
          io.local_endpoint=[this]{
            if (config::sunshine.port!=47989 || config::stream.lan_encryption_mode==config::ENCRYPTION_MODE_NEVER)
              throw "transport_host_configuration";
            return win::candidate_endpoint(cfg.service_url);
          };
          io.clock=[]{return GetTickCount64();};
          io.start=[this](const std::string &sid,const std::string &local,const std::string &peer,const std::string &key){
            require_current(true);
            auto seed=win::seed_base64(*identity);
            struct Erase { std::string &s; ~Erase(){OPENSSL_cleanse(s.data(),s.size());} } erase{seed};
            sidecar=std::make_unique<win::HostSidecar>();
            sidecar->start(sid,win::random_uuid(),local,peer,seed,key);
          };
          io.poll=[this]{ if(!sidecar)throw "transport_stopped";return sidecar->poll(); };
          io.sign=[this](const std::string &s){require_current(true);return win::sign(*identity,s);};
          io.authorize=[this](auto d){require_current(true);sidecar->authorize(d);};
          io.renew=[this](auto d){require_current(true);sidecar->renew(d);};
          io.stop=[this]{if(sidecar){sidecar->stop();sidecar.reset();}};
          session=std::make_unique<HostSessionWorker>(std::move(io),identity->installation,identity->host,"7.1.431.-1");
        }
        session->tick();
      }

      std::vector<Candidate> fetch_pending() {
        auto list = call(Endpoint::requests, json::object(), identity->host);
        if (id(list, "host_id") != identity->host) throw "wrong_host";
        const auto &items = list.at("items");
        if (!items.is_array() || items.size() > 128) throw "invalid_response";
        std::vector<Candidate> result;
        for (const auto &item : items) {
          try {
            if (id(item, "host_id") != identity->host || text(item, "state", 24) != "pending" ||
                item.value("client_installation_revoked", json(nullptr)) == true) continue;
            auto expiry = unix_time(item, "expires_at");
            if (expiry <= now()) continue;
            auto requester = id(item, "requester_user_id");
            auto label = requester;
            for (const auto *field : {"requester_login", "client_label"}) {
              try {
                auto value = text(item, field, 120);
                if (std::ranges::any_of(value, [](unsigned char c) { return c < 32 || c == 127; })) continue;
                if (field == std::string_view("requester_login")) label = std::move(value);
                else label += " / " + value;
              }
              catch (...) {}
            }
            auto fingerprint = text(item, "client_key_fingerprint", 128);
            if (!protocol::segment(fingerprint, 128)) continue;
            label += " [" + fingerprint.substr(0, 16) + "]";
            result.push_back({id(item, "id"), id(item, "nonce", 256), std::move(label), id(item, "client_installation_id"),
                              std::move(requester), std::move(fingerprint), expiry});
          }
          catch (...) { /* Do not expose or sign malformed rows. */ }
        }
        std::ranges::sort(result, {}, &Candidate::id);
        if (std::adjacent_find(result.begin(), result.end(), [](const auto &a, const auto &b) { return a.id == b.id; }) != result.end()) throw "invalid_response";
        return result;
      }

      void note_error(const char *reason) {
        if (session && session->busy()) session->cancel(false);
        if (!identity) session.reset();
        pending.clear();
        {
          std::lock_guard lock(published);
          displayed_candidates.clear();
        }
        online = false;
        last_error = std::string_view(reason) == "signed_out" ? nullptr : reason;
        if (std::string_view(reason) == "wrong_host") device_code = {};
      }

      void tick() {
        std::unique_lock lock(operations, std::try_to_lock);
        if (!lock || !running) return;
        synchronize();
        try {
          if (cfg.enabled && (!cleartext() || http_consent)) {
            if (!config::is_valid_kanade_service_url(cfg.service_url)) throw "invalid_origin";
            load_identity();
            poll_grant();
            if (identity && !identity->installation.empty()) {
              authenticate();
              if (!online || std::chrono::steady_clock::now() >= heartbeat_due) heartbeat();
              if (!online || std::chrono::steady_clock::now() >= pending_due) {
                pending = fetch_pending();
                pending_due = std::chrono::steady_clock::now() + 5s;
              }
              online = true;
              session_tick();
            }
          }
          last_error = nullptr;
        }
        catch (const char *reason) { note_error(reason); }
        catch (...) { note_error("invalid_response"); }
        synchronize();
        publish();
      }

      json perform(std::string_view name, const json &body) {
        require_current();
        if (!config::is_valid_kanade_service_url(cfg.service_url)) throw "invalid_origin";
        if (name == "consent-http") {
          if (!cleartext() || input(body, "origin", 2048) != cfg.service_url) throw "origin_mismatch";
          http_consent = true;
          load_identity();
          return publish();
        }
        if (name != "authorize" && name != "logout" && name != "approve" && name != "deny" &&
            name != "rotate-code" && name != "set-add-password") throw "unknown_action";
        require_current(true);
        load_identity();
        if (name == "authorize") {
          if (identity && !identity->installation.empty()) throw "already_bound";
          if (grant_expiry > now()) return publish();
          clear_grant();
          if (!identity) {
            win::Identity prepared;
            win::generate(prepared);
            require_current();
            win::save(cfg.service_url, prepared);
            identity = prepared;
          }
          const auto reply = call(Endpoint::grant, {{"role", "host"}, {"public_key", win::public_key(*identity)},
            {"label", win::computer_label()}}, {}, false);
          const auto expiry = unix_time(reply, "expires_at");
          const auto interval = unix_time(reply, "interval");
          if (expiry <= now() || expiry > now() + 3600 || interval < 1 || interval > 300) throw "invalid_response";
          auto code = id(reply, "user_code", 32);
          grant_secret = id(reply, "device_code", 256);
          user_code = std::move(code);
          grant_expiry = expiry;
          poll_interval = interval;
          poll_due = std::chrono::steady_clock::now() + std::chrono::seconds(interval);
          return publish();
        }
        if (name == "logout") {
          session.reset();
          if (!identity || identity->installation.empty()) return publish();
          try {
            // Do not retain a stale bearer across an explicit logout retry.
            drop_token();
            authenticate();
            call(Endpoint::logout, json::object());
          }
          catch (const char *reason) {
            if (std::string_view(reason) == "signed_out") return publish();
            throw;
          }
          forget_identity();
          return publish();
        }
        if (!identity || identity->installation.empty() || identity->host.empty() || !online) throw "offline";
        if (name == "approve" || name == "deny") {
          const auto target = input(body, "id", 64);
          Candidate expected;
          {
            std::lock_guard lock(published);
            const auto displayed = std::ranges::find(displayed_candidates, target, &Candidate::id);
            if (displayed == displayed_candidates.end() || displayed->expiry <= now()) throw "request_changed";
            expected = *displayed;
            displayed_candidates.erase(displayed);
          }
          authenticate();
          heartbeat();
          auto fresh = fetch_pending();
          const auto item = std::ranges::find(fresh, target, &Candidate::id);
          if (item == fresh.end() || *item != expected || item->expiry <= now()) throw "request_changed";
          const auto message = protocol::decision_message(item->id, item->nonce, item->expiry, identity->installation, identity->host, name);
          call(Endpoint::decision, {{"decision", name}, {"nonce", item->nonce}, {"proof", win::sign(*identity, message)}}, target, true, item->expiry);
          fresh.erase(item);
          pending = std::move(fresh);
        }
        else if (name == "rotate-code" || name == "set-add-password") {
          const auto password = name == "set-add-password" ? input(body, "password", 512) : std::string {};
          authenticate();
          heartbeat();
          if (name == "rotate-code") {
            device_code = {};
            const auto reply = call(Endpoint::rotate, json::object(), identity->host);
            if (id(reply, "id") != identity->host) throw "wrong_host";
            device_code = {id(reply, "device_code"), protocol::code_version(reply)};
            heartbeat();
          }
          else {
            const auto reply = call(Endpoint::password, {{"password", password}}, identity->host);
            if (!reply.empty() && id(reply, "id") != identity->host) throw "wrong_host";
          }
          pending.clear();
          std::lock_guard lock(published);
          displayed_candidates.clear();
        }
        else throw "unknown_action";
        return publish();
      }

    public:
      ~Connector() { stop(); }

      void start() {
        std::lock_guard lock(lifecycle);
        if (running.exchange(true)) return;
        try {
          worker = std::thread([this] {
            while (running) {
              const auto rev = revision.load();
              try { tick(); } catch (...) { /* Do not take Core down on a connector failure. */ }
              std::unique_lock lock(wait_mutex);
              wake.wait_for(lock, 500ms, [&] { return !running || revision.load() != rev; });
            }
          });
        }
        catch (...) { running = false; }
      }

      void stop() {
        std::lock_guard lock(lifecycle);
        if (!running.exchange(false)) return;
        changed();
        if (worker.joinable()) worker.join();
        std::lock_guard operation_lock(operations);
        reset();
      }

      void changed() {
        {
          std::lock_guard lock(wait_mutex);
          ++revision;
        }
        {
          std::lock_guard lock(published);
          latest = nullptr;
          latest_candidates.clear();
          displayed_candidates.clear();
        }
        wake.notify_all();
        std::unique_lock operation_lock(operations, std::try_to_lock);
        if (operation_lock) synchronize();
      }

      json status(bool showing = true) {
        const auto current = config::get_kanade_config();
        std::lock_guard lock(published);
        if (running && latest.is_object() && latest_revision == revision.load() && latest["enabled"] == current.enabled && latest["origin"] == current.service_url) {
          auto out = latest;
          if (std::chrono::steady_clock::now() >= latest_code_due) out.erase("device_code");
          if (out.contains("grant_expires_at") && out["grant_expires_at"].get<std::int64_t>() <= now()) {
            out.erase("user_code");
            out.erase("grant_expires_at");
            out["phase"] = "unbound";
          }
          if (showing) displayed_candidates = latest_candidates;
          auto &rows = out["pending"];
          for (auto it = rows.begin(); it != rows.end();) {
            if ((*it)["expires_at"].get<std::int64_t>() <= now()) it = rows.erase(it);
            else ++it;
          }
          return out;
        }
        if (showing) displayed_candidates.clear();
        return snapshot(current, true, !current.enabled ? "disabled" : current.service_url.starts_with("http://") ? "consent_required" : "offline");
      }

      json action(std::string_view name, const json &body) {
        std::unique_lock lock(operations, std::try_to_lock);
        if (!lock) return failed(status(false), "busy");
        synchronize();
        if (!cfg.enabled) return failed(publish(), "disabled");
        if (!running) return failed(status(false), "offline");
        try {
          last_error = nullptr;
          auto result = perform(name, body);
          require_current();
          return result;
        }
        catch (const char *reason) {
          note_error(reason);
          synchronize();
          try { return failed(publish(), reason); } catch (...) { return failed(status(false), reason); }
        }
        catch (...) {
          note_error("invalid_response");
          synchronize();
          try { return failed(publish(), "invalid_response"); } catch (...) { return failed(status(false), "invalid_response"); }
        }
      }
    };

    Connector &connector() {
      static Connector instance;
      return instance;
    }
#endif
  }

#ifdef _WIN32
  json status() { return connector().status(); }
  json action(std::string_view name, const json &body) { return connector().action(name, body); }
  void start() { connector().start(); }
  void stop() { connector().stop(); }
  void settings_changed() { connector().changed(); }
#else
  json status() { return snapshot(config::get_kanade_config(), false, "unsupported"); }
  json action(std::string_view, const json &) { return failed(status(), "unsupported"); }
  void start() {}
  void stop() {}
  void settings_changed() {}
#endif
}
