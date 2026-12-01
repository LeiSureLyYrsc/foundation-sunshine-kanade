// Legacy standalone sidecar fixture only; never linked into Sunshine.
#include "host_sidecar.h"

#ifdef _WIN32

#ifndef NOMINMAX
  #define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace kanade::host_connector::win {
  namespace {
    using Json = nlohmann::json;
    constexpr uint32_t max_payload = 8192;
    constexpr uint64_t launch_budget = 4000;
    constexpr uint64_t handshake_budget = 20000;
    constexpr uint64_t max_lease = 90000;
    constexpr wchar_t image_name[] = L"kanade-sidecar.exe";
    constexpr std::string_view image_pin = "a73e4b14137c2102545b0dec2d05809a66c8499dd6d514a54dfcdf8a0a998c77";
    constexpr char hex[] = "0123456789abcdef";

    // Only literal, non-secret diagnostic codes escape the worker.
    struct Failure { const char *reason; };
    void require(bool ok, const char *reason) {
      if (!ok) {
        throw Failure {reason};
      }
    }

    struct Handle {
      HANDLE value = nullptr;
      Handle() = default;
      explicit Handle(HANDLE h): value(h) {}
      Handle(Handle &&other) noexcept: value(std::exchange(other.value, nullptr)) {}
      Handle &operator=(Handle &&other) noexcept {
        Handle previous(std::exchange(value, std::exchange(other.value, nullptr)));
        return *this;
      }
      explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
      ~Handle() { if (*this) CloseHandle(value); }
    };

    struct SecretFrame {
      std::string bytes;
      ~SecretFrame() { if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size()); }
    };

    bool uuid(std::string_view text) {
      if (text.size() != 36 || text[14] != '4' || std::string_view("89ab").find(text[19]) == std::string_view::npos) return false;
      for (size_t i = 0; i < text.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
          if (text[i] != '-') return false;
        } else if (std::string_view(hex).find(text[i]) == std::string_view::npos) return false;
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
        size_t n = separator ? text.find(separator) : text.size();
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

    Json envelope(const std::string &session, const std::string &run, const char *type) {
      return {{"version", 1}, {"session_id", session}, {"run_id", run}, {"type", type}};
    }

    uint32_t frame_size(const char *header) {
      uint32_t size = 0;
      for (unsigned i = 0; i < 4; ++i) size |= uint32_t(static_cast<unsigned char>(header[i])) << (8 * i);
      require(size && size <= max_payload, "sidecar_frame_length");
      return size;
    }

    std::string frame(std::string payload) {
      require(!payload.empty() && payload.size() <= max_payload, "sidecar_frame_length");
      const auto size = payload.size();
      payload.insert(0, 4, '\0');
      for (unsigned i = 0; i < 4; ++i) payload[i] = static_cast<char>((size >> (8 * i)) & 255);
      return payload;
    }

    enum Stage { awaiting_prepared, awaiting_channel, awaiting_authorize, awaiting_ready, ready };

    bool valid_deadline(uint64_t deadline, uint64_t now, uint64_t previous = 0) {
      return deadline > now && deadline - now <= max_lease &&
             (!previous || (now < previous && deadline > previous));
    }

    Json inbound(const char *begin, const char *end, const std::string &session, const std::string &run, Stage &stage) {
      require(std::find(begin, end, '\0') == end &&
              !(end - begin >= 3 && std::string_view(begin, 3) == "\xef\xbb\xbf"), "sidecar_protocol");
      // All permitted values are scalars. Reject nesting early and detect even
      // duplicate keys with different escape spellings before the DOM merges them.
      std::vector<std::string> keys;
      const auto inspect = [&](int depth, Json::parse_event_t event, Json &value) {
        require(event != Json::parse_event_t::array_start && !(depth && event == Json::parse_event_t::object_start), "sidecar_protocol");
        if (event == Json::parse_event_t::key) {
          const auto &key = value.get_ref<const std::string &>();
          require(keys.size() < 5 && std::find(keys.begin(), keys.end(), key) == keys.end(), "sidecar_protocol");
          keys.push_back(key);
        }
        return true;
      };
      auto msg = Json::parse(begin, end, inspect, false);
      require(msg.is_object() && msg.contains("version") && msg["version"].is_number_integer() && msg["version"] == 1 &&
              msg.contains("session_id") && msg["session_id"] == session && msg.contains("run_id") && msg["run_id"] == run &&
              msg.contains("type") && msg["type"].is_string(), "sidecar_protocol");
      const auto &type = msg["type"].get_ref<const std::string &>();
      if (type == "prepared" && stage == awaiting_prepared && msg.size() == 4) {
        stage = awaiting_channel;
      } else if (type == "channel" && stage == awaiting_channel && msg.size() == 5 && msg.contains("exporter") &&
                 msg["exporter"].is_string() && base64_32(msg["exporter"].get_ref<const std::string &>())) {
        stage = awaiting_authorize;
      } else if (type == "ready" && stage == awaiting_ready && msg.size() == 4) {
        stage = ready;
      } else {
        throw Failure {"sidecar_protocol"};
      }
      return msg;
    }

    bool same_path(const std::wstring &a, const std::wstring &b) {
      return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
    }

    BY_HANDLE_FILE_INFORMATION file_info(HANDLE file, const std::wstring &path, bool directory) {
      BY_HANDLE_FILE_INFORMATION info {};
      std::vector<wchar_t> actual(32768);
      const auto len = GetFinalPathNameByHandleW(file, actual.data(), static_cast<DWORD>(actual.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
      require(len && len < actual.size() && same_path(std::wstring(actual.data(), len), L"\\\\?\\" + path) &&
              GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
              !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
              bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory && (directory || info.nNumberOfLinks == 1),
              "sidecar_image_unverified");
      return info;
    }

    Handle pin_path(const std::wstring &path, bool directory) {
      // A metadata-only directory open does not participate in share-access
      // checks. Include FILE_LIST_DIRECTORY to deny write and delete opens.
      Handle file(CreateFileW((L"\\\\?\\" + path).c_str(), directory ? FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES : GENERIC_READ,
                              FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT |
                              (directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_FLAG_SEQUENTIAL_SCAN), nullptr));
      require(bool(file), "sidecar_image_unverified");
      return file;
    }

    struct PinnedImage {
      std::wstring directory, path, native_path;
      std::vector<Handle> ancestors;
      Handle file;
      BY_HANDLE_FILE_INFORMATION info {};

      template<typename Check>
      explicit PinnedImage(Check check) {
        std::vector<wchar_t> module(32768);
        const auto len = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
        require(len >= 4 && len < module.size(), "sidecar_image_unverified");
        std::wstring exe(module.data(), len);
        if (exe.compare(0, 4, L"\\\\?\\") == 0) exe.erase(0, 4);
        require(exe.size() >= 4 && exe[1] == L':' && exe[2] == L'\\' && exe.find_first_of(L":/", 2) == exe.npos &&
                GetDriveTypeW(exe.substr(0, 3).c_str()) == DRIVE_FIXED, "sidecar_image_unverified");

        directory = exe.substr(0, std::max<size_t>(3, exe.rfind(L'\\')));
        path = directory + (directory.size() == 3 ? L"" : L"\\") + image_name;
        ancestors.push_back(pin_path(exe.substr(0, 3), true));
        const auto volume = file_info(ancestors.back().value, exe.substr(0, 3), true).dwVolumeSerialNumber;
        for (auto next = exe.find(L'\\', 3); next != exe.npos; next = exe.find(L'\\', next + 1)) {
          check();
          auto component = exe.substr(0, next);
          ancestors.push_back(pin_path(component, true));
          require(file_info(ancestors.back().value, component, true).dwVolumeSerialNumber == volume, "sidecar_image_unverified");
        }
        file = pin_path(path, false);
        info = file_info(file.value, path, false);
        const auto native_len = GetFinalPathNameByHandleW(file.value, module.data(), static_cast<DWORD>(module.size()),
                                                          FILE_NAME_NORMALIZED | VOLUME_NAME_NT);
        require(native_len && native_len < module.size(), "sidecar_image_unverified");
        native_path.assign(module.data(), native_len);
        LARGE_INTEGER size {};
        require(info.dwVolumeSerialNumber == volume && GetFileSizeEx(file.value, &size) && size.QuadPart > 0 &&
                size.QuadPart <= 128 * 1024 * 1024, "sidecar_image_unverified");
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        require(digest && EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) == 1, "sidecar_image_unverified");
        std::array<unsigned char, 65536> chunk;
        for (LONGLONG left = size.QuadPart; left > 0;) {
          check();
          DWORD count = 0;
          require(ReadFile(file.value, chunk.data(), static_cast<DWORD>(std::min<LONGLONG>(left, chunk.size())), &count, nullptr) &&
                  count && EVP_DigestUpdate(digest.get(), chunk.data(), count) == 1, "sidecar_image_unverified");
          left -= count;
        }
        std::array<unsigned char, 32> hash {};
        unsigned length = 0;
        require(EVP_DigestFinal_ex(digest.get(), hash.data(), &length) == 1 && length == hash.size(), "sidecar_image_unverified");
        for (size_t i = 0; i < hash.size(); ++i) {
          require(hex[hash[i] >> 4] == image_pin[i * 2] && hex[hash[i] & 15] == image_pin[i * 2 + 1], "sidecar_image_unverified");
        }
      }

      void verify_child(HANDLE process) const {
        std::vector<wchar_t> loaded(32768);
        DWORD length = static_cast<DWORD>(loaded.size());
        require(QueryFullProcessImageNameW(process, PROCESS_NAME_NATIVE, loaded.data(), &length) && length && length < loaded.size() &&
                same_path(std::wstring(loaded.data(), length), native_path), "sidecar_image_unverified");
        length = static_cast<DWORD>(loaded.size());
        require(QueryFullProcessImageNameW(process, 0, loaded.data(), &length) && length && length < loaded.size(), "sidecar_image_unverified");
        std::wstring actual(loaded.data(), length);
        if (actual.compare(0, 4, L"\\\\?\\") == 0) actual.erase(0, 4);
        require(same_path(actual, path), "sidecar_image_unverified");
        auto reopened = pin_path(actual, false);
        const auto after = file_info(reopened.value, actual, false);
        require(after.dwVolumeSerialNumber == info.dwVolumeSerialNumber && after.nFileIndexHigh == info.nFileIndexHigh &&
                after.nFileIndexLow == info.nFileIndexLow, "sidecar_image_unverified");
      }
    };

    struct Child {
      Handle job, process, thread;
      DWORD pid = 0;
      bool assigned = false;

      ~Child() {
        if (process && !assigned) TerminateProcess(process.value, 1);
        job = Handle {};  // kill-on-close; applies only to this attempt's job
      }

      void launch(const PinnedImage &image, const std::wstring &token) {
        job = Handle(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        require(job && SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)), "sidecar_launch_failed");
        const auto exact_image = L"\\\\?\\" + image.path;
        auto command = L"\"" + exact_image + L"\" --pipe " + token + L" --parent-pid " + std::to_wstring(GetCurrentProcessId());
        wchar_t empty_environment[2] {};
        STARTUPINFOW startup {};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION created {};
        require(CreateProcessW(exact_image.c_str(), command.data(), nullptr, nullptr, FALSE,
                               CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, empty_environment,
                               image.directory.c_str(), &startup, &created), "sidecar_launch_failed");
        process = Handle(created.hProcess);
        thread = Handle(created.hThread);
        pid = created.dwProcessId;
        assigned = AssignProcessToJobObject(job.value, process.value) != FALSE;
        require(assigned, "sidecar_launch_failed");
        image.verify_child(process.value);
      }

      void check_alive() const {
        require(WaitForSingleObject(process.value, 0) == WAIT_TIMEOUT, "sidecar_process_exited");
      }

      void prove_pid(HANDLE pipe) const {
        ULONG server = 0;
        check_alive();
        require(GetNamedPipeServerProcessId(pipe, &server) && server == pid, "sidecar_pipe_identity");
        check_alive();
      }
    };

    void prove_acl(HANDLE pipe) {
      HANDLE raw = nullptr;
      require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw), "sidecar_pipe_acl");
      Handle token(raw);
      DWORD size = 0;
      GetTokenInformation(token.value, TokenUser, nullptr, 0, &size);
      require(size && size <= 65536, "sidecar_pipe_acl");
      std::vector<BYTE> user(size);
      require(GetTokenInformation(token.value, TokenUser, user.data(), size, &size), "sidecar_pipe_acl");
      const auto sid = reinterpret_cast<TOKEN_USER *>(user.data())->User.Sid;
      PSID owner = nullptr;
      PACL dacl = nullptr;
      PSECURITY_DESCRIPTOR sd = nullptr;
      const auto result = GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                          &owner, nullptr, &dacl, nullptr, &sd);
      std::unique_ptr<void, decltype(&LocalFree)> descriptor(sd, LocalFree);
      SECURITY_DESCRIPTOR_CONTROL control {};
      DWORD revision = 0;
      void *entry = nullptr;
      require(result == ERROR_SUCCESS && owner && EqualSid(owner, sid) && dacl && IsValidAcl(dacl) && dacl->AceCount == 1 &&
              GetSecurityDescriptorControl(sd, &control, &revision) && (control & SE_DACL_PROTECTED) &&
              GetAce(dacl, 0, &entry), "sidecar_pipe_acl");
      const auto *ace = static_cast<const ACCESS_ALLOWED_ACE *>(entry);
      require(ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && !ace->Header.AceFlags &&
              ace->Header.AceSize == offsetof(ACCESS_ALLOWED_ACE, SidStart) + GetLengthSid(sid) &&
              ace->Mask == FILE_ALL_ACCESS && EqualSid(const_cast<DWORD *>(&ace->SidStart), sid), "sidecar_pipe_acl");
    }

    template<typename Bootstrap>
    void prove_pipe_and_start(const Child &child, HANDLE pipe, Bootstrap bootstrap) {
      child.prove_pid(pipe);
      prove_acl(pipe);
      DWORD mode = PIPE_READMODE_BYTE;
      require(SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr), "sidecar_pipe_io");
      child.prove_pid(pipe);
      bootstrap();
    }

    struct Pipe {
      Handle handle;
      Handle event {CreateEventW(nullptr, TRUE, FALSE, nullptr)};

      template<typename Check>
      DWORD transfer(bool writing, char *data, DWORD size, uint64_t deadline, HANDLE stop, const Child &child, Check check) {
        check(deadline);
        require(ResetEvent(event.value), "sidecar_pipe_io");
        OVERLAPPED io {};
        io.hEvent = event.value;
        DWORD done = 0;
        const auto started = writing ? WriteFile(handle.value, data, size, &done, &io) : ReadFile(handle.value, data, size, &done, &io);
        if (!started) {
          require(GetLastError() == ERROR_IO_PENDING, "sidecar_pipe_io");
          const HANDLE waits[] = {event.value, stop, child.process.value};
          const auto now = GetTickCount64();
          const auto wait = WaitForMultipleObjects(3, waits, FALSE, deadline > now ? static_cast<DWORD>(deadline - now) : 0);
          if (wait != WAIT_OBJECT_0) {
            CancelIoEx(handle.value, &io);
            // The kernel owns both the buffer and OVERLAPPED until completion.
            // This is a local NPFS operation, not cancellation by the peer.
            GetOverlappedResult(handle.value, &io, &done, TRUE);
            check(deadline);
            throw Failure {"sidecar_pipe_io"};
          }
          require(GetOverlappedResult(handle.value, &io, &done, FALSE), "sidecar_pipe_io");
        }
        require(done > 0 && done <= size, "sidecar_pipe_io");
        check(deadline);
        return done;
      }
    };
  }  // namespace

  struct HostSidecar::Impl {
    std::mutex mutex;
    Handle stop_event {CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::thread worker;
    std::deque<Json> frames;
    const char *failure = nullptr;
    std::optional<uint64_t> pending;
    bool stopped = false;
    bool started = false;
    bool channel_delivered = false;
    bool ready_delivered = false;
    uint64_t requested_deadline = 0;

    void fail(const char *reason) {
      std::lock_guard lock(mutex);
      if (!stopped) failure = reason;
      frames.clear();
    }

    void run(const std::string &session, const std::string &run_id, SecretFrame &start_frame, uint64_t launch_until) {
      const auto check_launch = [&] {
        require(WaitForSingleObject(stop_event.value, 0) == WAIT_TIMEOUT, "sidecar_stopped");
        require(GetTickCount64() < launch_until, "sidecar_start_timeout");
      };
      check_launch();
      PinnedImage image(check_launch);
      std::array<unsigned char, 16> random {};
      require(RAND_bytes(random.data(), static_cast<int>(random.size())) == 1, "sidecar_random_failed");
      std::wstring token;
      for (const auto byte : random) {
        token.push_back(hex[byte >> 4]);
        token.push_back(hex[byte & 15]);
      }
      check_launch();
      Child child;
      child.launch(image, token);
      check_launch();
      require(ResumeThread(child.thread.value) == 1, "sidecar_launch_failed");

      Pipe pipe;
      require(bool(pipe.event), "sidecar_pipe_io");
      const auto name = L"\\\\.\\pipe\\Kanade-REM2-" + token;
      for (;;) {
        check_launch();
        child.check_alive();
        pipe.handle = Handle(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                         FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        if (pipe.handle) break;
        const auto error = GetLastError();
        require(error == ERROR_PIPE_BUSY || error == ERROR_FILE_NOT_FOUND, "sidecar_pipe_open");
        WaitForSingleObject(stop_event.value, 20);
      }
      const auto check_io = [&](uint64_t until) {
        require(WaitForSingleObject(stop_event.value, 0) == WAIT_TIMEOUT, "sidecar_stopped");
        child.check_alive();
        require(GetTickCount64() < until, "sidecar_timeout");
      };
      const auto send = [&](std::string &bytes, uint64_t until, HANDLE stop, auto check) {
        for (size_t offset = 0; offset < bytes.size();) {
          offset += pipe.transfer(true, bytes.data() + offset, static_cast<DWORD>(bytes.size() - offset), until, stop, child, check);
        }
      };
      prove_pipe_and_start(child, pipe.handle.value, [&] {
        check_launch();
        send(start_frame.bytes, launch_until, stop_event.value, check_io);
      });
      SecureZeroMemory(start_frame.bytes.data(), start_frame.bytes.size());
      start_frame.bytes.clear();

      auto phase_until = GetTickCount64() + handshake_budget;
      uint64_t lease_until = 0;
      uint64_t partial_until = 0;
      Stage stage = awaiting_prepared;
      std::array<char, 4 + max_payload> buffer;
      size_t used = 0;
      size_t expected = 4;
      for (;;) {
        if (WaitForSingleObject(stop_event.value, 0) == WAIT_OBJECT_0) {
          // Best effort graceful stop, with its own short budget. The job guard
          // always closes even if the pipe is already broken.
          auto bytes = frame(envelope(session, run_id, "stop").dump());
          const auto stop_check = [&](uint64_t until) {
            child.check_alive();
            require(GetTickCount64() < until, "sidecar_stopped");
          };
          Handle grace(CreateEventW(nullptr, TRUE, FALSE, nullptr));
          if (grace) send(bytes, GetTickCount64() + 100, grace.value, stop_check);
          return;
        }
        const auto now = GetTickCount64();
        auto until = stage == ready ? lease_until : phase_until;
        if (lease_until) until = std::min(until, lease_until);
        if (partial_until) until = std::min(until, partial_until);
        check_io(until);

        std::optional<uint64_t> command;
        {
          std::lock_guard lock(mutex);
          command.swap(pending);
        }
        if (command) {
          const auto renew = lease_until != 0;
          require((renew ? stage == ready : stage == awaiting_authorize) &&
                  valid_deadline(*command, now, lease_until), "sidecar_deadline_invalid");
          auto msg = envelope(session, run_id, renew ? "renew" : "authorize");
          msg["deadline_ms"] = *command;
          auto bytes = frame(msg.dump());
          send(bytes, std::min({until, *command, now + 500}), stop_event.value, check_io);
          lease_until = *command;
          if (!renew) {
            stage = awaiting_ready;
            phase_until = GetTickCount64() + launch_budget;
          }
          continue;
        }

        DWORD available = 0;
        require(PeekNamedPipe(pipe.handle.value, nullptr, 0, nullptr, &available, nullptr), "sidecar_pipe_closed");
        if (!available) {
          // The pipe is overlapped; peek never needs to wait for a frame.
          WaitForSingleObject(stop_event.value, 10);
          continue;
        }
        if (!partial_until) partial_until = now + 1000;
        used += pipe.transfer(false, buffer.data() + used, static_cast<DWORD>(std::min<size_t>(available, expected - used)),
                              std::min(until, partial_until), stop_event.value, child, check_io);
        if (used < expected) continue;
        if (expected == 4) {
          expected += frame_size(buffer.data());
          continue;
        }
        auto msg = inbound(buffer.data() + 4, buffer.data() + used, session, run_id, stage);
        used = 0;
        expected = 4;
        partial_until = 0;
        if (stage == awaiting_authorize) phase_until = GetTickCount64() + handshake_budget;
        std::lock_guard lock(mutex);
        if (!stopped) frames.push_back(std::move(msg));
      }
    }
  };

  HostSidecar::HostSidecar(): impl_(std::make_unique<Impl>()) {}

  HostSidecar::~HostSidecar() {
    stop();
    if (impl_->worker.joinable()) impl_->worker.join();
  }

  void HostSidecar::start(const std::string &session_id, const std::string &run_id, const std::string &local,
                          const std::string &peer, const std::string &local_seed_b64, const std::string &peer_key_b64) {
    std::lock_guard lock(impl_->mutex);
    if (impl_->started || impl_->stopped) throw std::runtime_error("sidecar_already_used");
    impl_->started = true;
    if (!uuid(session_id) || !uuid(run_id) || !endpoint(local) || !endpoint(peer) ||
        !base64_32(local_seed_b64) || !base64_32(peer_key_b64)) {
      impl_->failure = "sidecar_start_invalid";
      return;
    }
    if (!impl_->stop_event) {
      impl_->failure = "sidecar_launch_failed";
      return;
    }

    try {
      auto bytes = std::make_unique<SecretFrame>();
      // All fields have already been restricted to safe JSON string alphabets.
      // Construct directly to avoid retaining a second seed inside a JSON DOM.
      auto command = envelope(session_id, run_id, "start");
      command["role"] = "host";
      command["local"] = local;
      command["peer"] = peer;
      command["peer_key"] = peer_key_b64;
      bytes->bytes = command.dump();
      bytes->bytes.reserve(bytes->bytes.size() + 80);
      bytes->bytes.pop_back();
      bytes->bytes += ",\"local_seed\":\"";
      bytes->bytes += local_seed_b64;
      bytes->bytes += "\"}";
      bytes->bytes = frame(std::move(bytes->bytes));
      const auto launch_until = GetTickCount64() + launch_budget;
      impl_->worker = std::thread([state = impl_.get(), session_id, run_id, launch_until, bytes = std::move(bytes)] {
        try {
          state->run(session_id, run_id, *bytes, launch_until);
        } catch (const Failure &error) {
          state->fail(error.reason);
        } catch (...) {
          state->fail("sidecar_internal_error");
        }
      });
    } catch (...) {
      impl_->failure = "sidecar_launch_failed";
    }
  }

  std::optional<Json> HostSidecar::poll() {
    std::lock_guard lock(impl_->mutex);
    if (impl_->stopped) return std::nullopt;
    if (impl_->failure) throw std::runtime_error(impl_->failure);
    if (impl_->frames.empty()) return std::nullopt;
    auto next = std::move(impl_->frames.front());
    impl_->frames.pop_front();
    impl_->channel_delivered |= next["type"] == "channel";
    impl_->ready_delivered |= next["type"] == "ready";
    return next;
  }

  void HostSidecar::authorize(uint64_t deadline_ms) {
    std::lock_guard lock(impl_->mutex);
    if (impl_->failure) throw std::runtime_error(impl_->failure);
    const auto now = GetTickCount64();
    if (impl_->stopped || !impl_->channel_delivered || impl_->requested_deadline || !valid_deadline(deadline_ms, now)) {
      throw std::runtime_error("sidecar_authorize_invalid");
    }
    impl_->pending = impl_->requested_deadline = deadline_ms;
  }

  void HostSidecar::renew(uint64_t deadline_ms) {
    std::lock_guard lock(impl_->mutex);
    if (impl_->failure) throw std::runtime_error(impl_->failure);
    const auto now = GetTickCount64();
    if (impl_->stopped || !impl_->ready_delivered || !valid_deadline(deadline_ms, now, impl_->requested_deadline)) {
      throw std::runtime_error("sidecar_renew_invalid");
    }
    impl_->pending = impl_->requested_deadline = deadline_ms;
  }

  void HostSidecar::stop() noexcept {
    std::lock_guard lock(impl_->mutex);
    impl_->stopped = true;
    impl_->frames.clear();
    if (impl_->stop_event) SetEvent(impl_->stop_event.value);
  }
}  // namespace kanade::host_connector::win

#endif  // _WIN32
