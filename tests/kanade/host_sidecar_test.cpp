// Standalone Windows white-box test: compile this translation unit alone (do
// not separately link host_sidecar.cpp), with nlohmann_json, OpenSSL::Crypto
// and advapi32. Run from a scratch directory containing only the test binary.
#include "../../src/kanade/host_sidecar.cpp"

#include <chrono>
#include <filesystem>
#include <iostream>

namespace {
  using namespace kanade::host_connector::win;
  using namespace std::chrono_literals;
  const std::string session = "00000000-0000-4000-8000-000000000001";
  const std::string run = "00000000-0000-4000-8000-000000000002";
  const std::string key = std::string(43, 'A') + '=';

  void check(bool result, const char *label) {
    if (!result) throw std::runtime_error(label);
  }

  template<class Fn>
  void rejects(Fn fn, std::string_view reason) {
    try {
      fn();
    } catch (const Failure &e) {
      check(e.reason == reason, "wrong wire rejection");
      return;
    } catch (const std::runtime_error &e) {
      check(e.what() == reason, "wrong public rejection");
      return;
    }
    throw std::runtime_error("missing rejection");
  }

  Json parse(std::string_view text, Stage &stage) {
    return inbound(text.data(), text.data() + text.size(), session, run, stage);
  }

  void wire() {
    check(uuid(session) && !uuid("00000000-0000-4000-8000-00000000000A"), "canonical attempt IDs");
    check(base64_32(key) && !base64_32(std::string(42, 'A') + "B="), "canonical key padding bits");
    check(endpoint("192.0.2.2:65535") && !endpoint("192.0.002.2:81") && !endpoint("192.0.2.2:47990"), "numeric endpoints");
    const auto largest = frame(std::string(8192, 'x'));
    check(largest.size() == 8196 && largest[0] == 0 && largest[1] == 32 && frame_size(largest.data()) == 8192, "LE max length");
    rejects([] { frame_size("\0\0\0\0"); }, "sidecar_frame_length");
    rejects([] { frame_size("\x01\x20\0\0"); }, "sidecar_frame_length");
    check(valid_deadline(90001, 1) && !valid_deadline(90002, 1) && !valid_deadline(1, 1), "lease range");
    check(valid_deadline(20, 5, 10) && !valid_deadline(10, 5, 10) && !valid_deadline(20, 10, 10), "strict live renewal");

    Stage stage = awaiting_prepared;
    auto prepared = envelope(session, run, "prepared");
    auto invalid = prepared;
    invalid["version"] = 1.0;
    rejects([&] { parse(invalid.dump(), stage); }, "sidecar_protocol");
    invalid = prepared;
    invalid["run_id"] = session;
    rejects([&] { parse(invalid.dump(), stage); }, "sidecar_protocol");
    auto duplicate = prepared.dump();
    duplicate.pop_back();
    duplicate += R"(,"\u0074ype":"prepared"})";
    rejects([&] { parse(duplicate, stage); }, "sidecar_protocol");
    rejects([&] { parse(prepared.dump() + "[]", stage); }, "sidecar_protocol");
    rejects([&] { parse(prepared.dump() + '\0' + "ignored", stage); }, "sidecar_protocol");
    const auto bad_utf8 = std::string("{\"type\":\"") + char(0xff) + "\"}";
    rejects([&] { parse(bad_utf8, stage); }, "sidecar_protocol");
    check(parse(prepared.dump(), stage) == prepared && stage == awaiting_channel, "prepared");
    rejects([&] { parse(prepared.dump(), stage); }, "sidecar_protocol");

    auto channel = envelope(session, run, "channel");
    channel["exporter"] = std::string(42, 'A') + "B=";
    rejects([&] { parse(channel.dump(), stage); }, "sidecar_protocol");
    channel["exporter"] = key;
    check(parse(channel.dump(), stage) == channel && stage == awaiting_authorize, "channel");
    const auto ready_frame = envelope(session, run, "ready");
    rejects([&] { parse(ready_frame.dump(), stage); }, "sidecar_protocol");
    stage = awaiting_ready;
    check(parse(ready_frame.dump(), stage) == ready_frame && stage == ready, "ready");
    rejects([&] { parse(ready_frame.dump(), stage); }, "sidecar_protocol");
  }

  void wrong_pid() {
    std::array<unsigned char, 16> random {};
    check(RAND_bytes(random.data(), static_cast<int>(random.size())) == 1, "test pipe randomness");
    std::wstring name = L"\\\\.\\pipe\\Kanade-sidecar-test-";
    for (const auto byte : random) {
      name += hex[byte >> 4];
      name += hex[byte & 15];
    }
    Handle server(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                    PIPE_TYPE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                    1, 8192, 8192, 0, nullptr));
    check(bool(server), "test server");
    Handle client(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
    check(bool(client), "test client");
    check(ConnectNamedPipe(server.value, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED, "test pipe connected");

    Child expected;
    // Synchronize-only handle: the test guard cannot terminate this process.
    expected.process = Handle(OpenProcess(SYNCHRONIZE, FALSE, GetCurrentProcessId()));
    check(bool(expected.process), "test process handle");
    expected.assigned = true;
    rejects([&] { prove_pipe_and_start(expected, client.value, [] { check(false, "bootstrap must not run"); }); }, "sidecar_pipe_identity");
    DWORD available = 1;
    check(PeekNamedPipe(server.value, nullptr, 0, nullptr, &available, nullptr) && !available, "no bytes sent before proof");
  }

  void supervisor() {
    HostSidecar adapter;
    check(!adapter.poll(), "initial poll");
    rejects([&] { adapter.authorize(GetTickCount64() + 1000); }, "sidecar_authorize_invalid");
    rejects([&] { adapter.renew(GetTickCount64() + 1000); }, "sidecar_renew_invalid");
    adapter.start(session, run, "not-an-address", "192.0.2.3:40000", key, key);
    rejects([&] { adapter.poll(); }, "sidecar_start_invalid");
    rejects([&] { adapter.poll(); }, "sidecar_start_invalid");
    rejects([&] { adapter.start(run, session, "192.0.2.2:40000", "192.0.2.3:40000", key, key); }, "sidecar_already_used");
    adapter.stop();
    adapter.stop();
    check(!adapter.poll(), "poll after explicit stop");
  }

  void wrong_pin() {
    // CREATE_NEW never overwrites a real adjacent image. Run in a scratch
    // directory to keep this fixture isolated from production installations.
    wchar_t module[32768] {};
    const auto length = GetModuleFileNameW(nullptr, module, 32768);
    check(length && length < 32768, "test image path");
    const auto path = std::filesystem::path(module).parent_path() / L"kanade-sidecar.exe";
    struct Fixture {
      const std::filesystem::path &path;
      bool created = false;
      ~Fixture() { if (created) DeleteFileW(path.c_str()); }
    } fixture {path};
    const auto other = path.parent_path() / L"not-kanade-sidecar.exe";
    Fixture wrong_name {other};
    {
      Handle fake(CreateFileW(other.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
      check(bool(fake), "wrong name fixture");
      wrong_name.created = true;
    }
    check(GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND,
          "test requires unused adjacent sidecar path");
    rejects([] { PinnedImage image([] {}); }, "sidecar_image_unverified");
    {
      Handle fake(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
      check(bool(fake), "test requires an unused adjacent sidecar path");
      fixture.created = true;
      DWORD written = 0;
      check(WriteFile(fake.value, "not the approved image", 22, &written, nullptr) && written == 22, "fixture write");
    }

    HostSidecar adapter;
    adapter.start(session, run, "192.0.2.2:40000", "192.0.2.3:40000", key, key);
    const auto until = std::chrono::steady_clock::now() + 5s;
    rejects([&] {
      do {
        check(!adapter.poll(), "wrong pin returned a frame");
        std::this_thread::sleep_for(10ms);
      } while (std::chrono::steady_clock::now() < until);
    }, "sidecar_image_unverified");
    rejects([&] { adapter.poll(); }, "sidecar_image_unverified");
  }
}

int main() {
  try {
    wire();
    supervisor();
    wrong_pid();
    wrong_pin();
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
