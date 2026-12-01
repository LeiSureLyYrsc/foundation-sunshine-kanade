// Real archive, real loopback session, no sidecar image or signed-in service.
#include <winsock2.h>
#include <windows.h>
#include <kanade_transport.h>
#include <openssl/evp.h>

#include "../../src/kanade/host_transport.h"

#include <array>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

namespace {
  using kanade::host_connector::win::HostTransport;
  using json = nlohmann::json;
  using namespace std::chrono_literals;
  const std::string session = "00000000-0000-4000-8000-000000000001";
  const std::string host_run = "00000000-0000-4000-8000-000000000002";
  const std::string peer_run = "00000000-0000-4000-8000-000000000003";

  void check(bool condition, const char *label) {
    if (!condition) throw std::runtime_error(label);
  }

  struct Winsock {
    Winsock() { WSADATA data; check(WSAStartup(MAKEWORD(2, 2), &data) == 0, "WSAStartup"); }
    ~Winsock() { WSACleanup(); }
  };

  struct Udp {
    explicit Udp(unsigned port = 0) {
      const SOCKET next = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
      check(next != INVALID_SOCKET, "loopback socket");
      const BOOL exclusive = TRUE;
      sockaddr_in address {};
      address.sin_family = AF_INET;
      address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      address.sin_port = htons(port);
      if (setsockopt(next, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&exclusive), sizeof(exclusive)) ||
          bind(next, reinterpret_cast<const sockaddr *>(&address), sizeof(address))) {
        closesocket(next);
        throw std::runtime_error("exclusive loopback bind");
      }
      value = next;
    }
    ~Udp() { closesocket(value); }
    Udp(const Udp &) = delete;
    unsigned port() const {
      sockaddr_in address {};
      int size = sizeof(address);
      check(!getsockname(value, reinterpret_cast<sockaddr *>(&address), &size), "loopback port");
      return ntohs(address.sin_port);
    }
    SOCKET value;
  };

  std::string b64(const std::array<unsigned char, 32> &key) {
    std::array<unsigned char, 45> result {};
    check(EVP_EncodeBlock(result.data(), key.data(), key.size()) == 44, "base64");
    return {reinterpret_cast<const char *>(result.data()), 44};
  }

  std::pair<std::string, std::string> key_pair(unsigned char tag) {
    std::array<unsigned char, 32> seed {}, pub {};
    seed.fill(tag);
    const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
      EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed.data(), seed.size()), EVP_PKEY_free);
    auto length = pub.size();
    check(key && EVP_PKEY_get_raw_public_key(key.get(), pub.data(), &length) == 1 && length == pub.size(), "Ed25519");
    return {b64(seed), b64(pub)};
  }

  struct Peer {
    std::uint64_t handle = kanade_transport_open();
    ~Peer() { close(); }
    void close() {
      if (const auto active = std::exchange(handle, 0)) kanade_transport_close(active);
    }
    void send(json message) const {
      message.update(json {{"version", 1}, {"session_id", session}, {"run_id", peer_run}});
      const auto bytes = message.dump();
      check(!kanade_transport_send(handle, reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size()), "peer send");
    }
    int poll(std::array<std::uint8_t, 8192> &bytes) const {
      return kanade_transport_poll(handle, bytes.data(), bytes.size());
    }
  };

  template<class Poll>
  json expect(Poll poll, const char *type) {
    const auto until = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < until) {
      if (auto message = poll()) {
        check(message->at("type") == type, "unexpected transport status");
        return std::move(*message);
      }
      std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error(type);
  }

  struct Child {
    HANDLE process = nullptr, output = nullptr;
    Child(const std::wstring &exe, unsigned host_port, unsigned peer_port) {
      SECURITY_ATTRIBUTES inherit {sizeof(inherit), nullptr, TRUE};
      HANDLE writer = nullptr;
      check(CreatePipe(&output, &writer, &inherit, 0), "peer control pipe");
      const auto null_io = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
      STARTUPINFOW startup {};
      startup.cb = sizeof(startup);
      startup.dwFlags = STARTF_USESTDHANDLES;
      startup.hStdInput = startup.hStdError = null_io;
      startup.hStdOutput = writer;
      PROCESS_INFORMATION info {};
      auto cmd = L"\"" + exe + L"\" --peer " + std::to_wstring(host_port) + L" " + std::to_wstring(peer_port);
      const auto launched = null_io != INVALID_HANDLE_VALUE && SetHandleInformation(output, HANDLE_FLAG_INHERIT, 0) &&
        CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info);
      if (null_io != INVALID_HANDLE_VALUE) CloseHandle(null_io);
      CloseHandle(writer);
      if (!launched) {
        CloseHandle(output);
        throw std::runtime_error("launch peer fixture");
      }
      CloseHandle(info.hThread);
      process = info.hProcess;
    }
    ~Child() {
      if (WaitForSingleObject(process, 1000) == WAIT_TIMEOUT) {
        // Failure cleanup for this test-owned process only.
        TerminateProcess(process, 1);
        WaitForSingleObject(process, INFINITE);
      }
      CloseHandle(process);
      CloseHandle(output);
    }
    std::string ready_binding() {
      const auto until = std::chrono::steady_clock::now() + 5s;
      while (std::chrono::steady_clock::now() < until && WaitForSingleObject(process, 0) == WAIT_TIMEOUT) {
        DWORD available = 0;
        if (PeekNamedPipe(output, nullptr, 0, nullptr, &available, nullptr) && available >= 44) {
          std::string binding(44, '\0');
          DWORD size = 0;
          check(ReadFile(output, binding.data(), binding.size(), &size, nullptr) && size == binding.size(), "read peer binding");
          return binding;
        }
        std::this_thread::sleep_for(5ms);
      }
      if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) finish();
      throw std::runtime_error("peer fixture did not report ready");
    }
    std::string finish() {
      check(WaitForSingleObject(process, 6000) == WAIT_OBJECT_0, "peer fixture did not exit");
      std::array<char, 512> text {};
      DWORD size = 0, code = 1;
      ReadFile(output, text.data(), text.size(), &size, nullptr);
      check(GetExitCodeProcess(process, &code), "peer exit code");
      if (code != 0) throw std::runtime_error("peer fixture: " + std::string(text.data(), size));
      return {text.data(), size};
    }
  };

  void run_peer(unsigned host_port, unsigned peer_port) {
    Winsock winsock;
    const auto peer_seed = key_pair(2).first;
    const auto host_key = key_pair(1).second;
    Peer peer;
    check(peer.handle != 0, "peer open");
    peer.send({{"type", "start"}, {"role", "client"}, {"local", "127.0.0.1:" + std::to_string(peer_port)},
               {"peer", "127.0.0.1:" + std::to_string(host_port)}, {"local_seed", peer_seed}, {"peer_key", host_key}});
    const auto poll_peer = [&]() -> std::optional<json> {
      std::array<std::uint8_t, 8192> bytes;
      const auto size = peer.poll(bytes);
      check(size >= 0 && static_cast<std::size_t>(size) <= bytes.size(), "peer poll");
      if (!size) return std::nullopt;
      return json::parse(bytes.begin(), bytes.begin() + size);
    };
    expect(poll_peer, "prepared");
    const auto channel = expect(poll_peer, "channel");
    const std::uint64_t deadline = GetTickCount64() + 30000;
    peer.send({{"type", "authorize"}, {"deadline_ms", deadline}});
    expect(poll_peer, "ready");
    peer.send({{"type", "renew"}, {"deadline_ms", deadline + 10000}});
    std::cout << channel.at("exporter").get<std::string>() << std::flush;

    std::array<std::uint8_t, 8192> bytes;
    const auto until = std::chrono::steady_clock::now() + 10s;
    while (peer.poll(bytes) >= 0 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(5ms);
    check(peer.poll(bytes) < 0 && peer.poll(bytes) < 0, "peer terminal state must remain observable");
    peer.close();
    Udp peer_rebound(peer_port);
  }

  void run() {
    Winsock winsock;
    check(kanade_transport_abi() == 1, "transport ABI");
    const auto [host_port, peer_port] = [] {
      Udp one, two;
      return std::pair(one.port(), two.port());
    }();
    const auto host_endpoint = "127.0.0.1:" + std::to_string(host_port);
    const auto peer_endpoint = "127.0.0.1:" + std::to_string(peer_port);
    const auto host_seed = key_pair(1).first;
    const auto peer_key = key_pair(2).second;
    HostTransport host;
    const auto poll_host = [&] { return host.poll(); };
    host.start(session, host_run, host_endpoint, peer_endpoint, host_seed, peer_key);
    expect(poll_host, "prepared");
    std::wstring exe(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, exe.data(), exe.size());
    check(length && length < exe.size(), "resolve peer fixture image");
    exe.resize(length);
    Child peer(exe, host_port, peer_port);
    const auto host_channel = expect(poll_host, "channel");

    const std::uint64_t deadline = GetTickCount64() + 30000;
    host.authorize(deadline);
    expect(poll_host, "ready");
    host.renew(deadline + 10000);
    check(host_channel.at("exporter") == peer.ready_binding(), "authenticated channel binding");

    const auto closing = std::chrono::steady_clock::now();
    host.stop();
    host.stop();
    check(std::chrono::steady_clock::now() - closing < 2s, "synchronous close took too long");
    check(!host.poll(), "closed host must not expose queued statuses");
    Udp rebound(host_port);  // The same port must be available immediately on return from close.
    check(peer.finish().empty(), "unexpected peer output");
  }
}

int main(int argc, char **argv) {
  try {
    if (argc == 4 && std::string_view(argv[1]) == "--peer") {
      run_peer(std::stoul(argv[2]), std::stoul(argv[3]));
    } else {
      check(argc == 1, "unexpected fixture arguments");
      run();
    }
    return 0;
  } catch (const std::exception &error) {
    auto &output = argc == 4 ? std::cout : std::cerr;
    output << "Kanade host transport test: " << error.what() << '\n';
    return 1;
  }
}
