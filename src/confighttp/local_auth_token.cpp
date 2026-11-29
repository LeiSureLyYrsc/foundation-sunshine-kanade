/**
 * @file src/confighttp/local_auth_token.cpp
 * @brief Per-process credential file and constant-time matcher.
 *
 * The Windows file DACL follows Microsoft Learn's DACL model: an explicit,
 * protected DACL names SYSTEM, BUILTIN\\Administrators and the active interactive
 * user rather than inheriting an installation-directory default
 * [ds5-ms-acl-20261107] [ds5-ms-set-entries-acl-20261107]. For a non-SYSTEM
 * local-token publisher only, the user ACE also grants DELETE so the publisher
 * can atomically rename its own file. That file is explicitly owned by its
 * TokenUser SID and an OWNER RIGHTS deny prevents implicit owner WRITE_DAC;
 * SYSTEM-published GUI access and other restricted files remain read-only. The
 * Windows file is created with that descriptor and replaced atomically using
 * the documented file APIs [ds5-ms-createfilew-20261107] [ds5-ms-movefileexw-20261107].
 * POSIX files use owner-only mode bits [ds5-posix-chmod-20261107]. The value is
 * compared with OpenSSL's constant-time primitive
 * [ds5-openssl-crypto-memcmp-20261107]. A named pipe was considered, but its
 * documented default grants Everyone read access, so this file uses an
 * explicit DACL instead [ds5-ms-named-pipe-security-20261107].
 */

#include "local_auth_token.h"

#include "src/config.h"
#include "src/crypto.h"
#include "src/file_handler.h"
#include "src/logging.h"
#ifdef _WIN32
  #include "src/platform/windows/misc.h"
#endif
#include "src/utility.h"

#ifdef _WIN32
  #include <aclapi.h>
  #include <windows.h>
#else
  #include <sys/stat.h>
#endif

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <openssl/crypto.h>

namespace confighttp::local_auth_token {
  namespace {
    constexpr auto token_file_name = "local-auth.token";
    constexpr std::size_t token_bytes = 32;

    std::mutex token_mutex;
    std::string current_token;

#ifdef _WIN32
    constexpr auto rotation_retry_delay = std::chrono::seconds(30);
    void
    log_win32_failure(const char *file_kind, const char *stage, DWORD code) {
      BOOST_LOG(error) << "Could not publish " << file_kind << ": stage=" << stage << " win32_error=" << code;
    }

    struct user_identity_t {
      bool system = false;
      std::vector<BYTE> sid;
    };

    std::mutex monitor_mutex;
    std::condition_variable monitor_condition;
    bool monitor_stop = false;
    std::thread monitor_thread;
    user_identity_t current_identity;
    std::chrono::steady_clock::time_point next_rotation_attempt;
#endif

    std::filesystem::path
    token_path() {
      const auto configured = file_handler::path_from_utf8(config::sunshine.config_file);
      if (configured.has_parent_path()) {
        return configured.parent_path() / token_file_name;
      }
      return std::filesystem::current_path() / token_file_name;
    }

    std::filesystem::path
    temporary_path(const std::filesystem::path &path) {
      const auto suffix = util::hex_vec(crypto::rand(16));
      return path.parent_path() / (path.filename().string() + ".tmp-" + suffix);
    }

#ifdef _WIN32
    struct security_material_t {
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      std::vector<BYTE> system_sid_storage;
      std::vector<BYTE> administrators_sid_storage;
      std::vector<BYTE> user_sid_storage;
      std::vector<BYTE> owner_rights_sid_storage;
      PSID system_sid = nullptr;
      PSID administrators_sid = nullptr;
      PSID user_sid = nullptr;
      PSID owner_rights_sid = nullptr;
      PACL acl = nullptr;

      security_material_t() = default;
      security_material_t(const security_material_t &) = delete;
      security_material_t &
      operator=(const security_material_t &) = delete;

      ~security_material_t() {
        if (acl) LocalFree(acl);
        if (descriptor) LocalFree(descriptor);
      }
    };

    bool
    make_well_known_sid(WELL_KNOWN_SID_TYPE type, std::vector<BYTE> &storage, PSID &sid, const char *file_kind) {
      DWORD size = 0;
      CreateWellKnownSid(type, nullptr, nullptr, &size);
      const auto size_error = GetLastError();
      if (size == 0 || size_error != ERROR_INSUFFICIENT_BUFFER) {
        log_win32_failure(file_kind, "CreateWellKnownSid(size)", size_error);
        return false;
      }
      storage.resize(size);
      sid = storage.data();
      if (!CreateWellKnownSid(type, nullptr, sid, &size)) {
        const auto error = GetLastError();
        log_win32_failure(file_kind, "CreateWellKnownSid", error);
        return false;
      }
      return true;
    }

    bool
    sid_from_token(HANDLE token, std::vector<BYTE> &storage) {
      DWORD size = 0;
      GetTokenInformation(token, TokenUser, nullptr, 0, &size);
      if (size == 0 || GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
      std::vector<BYTE> token_data(size);
      if (!GetTokenInformation(token, TokenUser, token_data.data(), size, &size)) return false;
      const auto *user = reinterpret_cast<const TOKEN_USER *>(token_data.data());
      const DWORD sid_size = GetLengthSid(user->User.Sid);
      storage.resize(sid_size);
      std::memcpy(storage.data(), user->User.Sid, sid_size);
      return IsValidSid(storage.data()) != FALSE;
    }

    bool
    query_user_identity(user_identity_t &identity) {
      // The GUI may run in a different session from a SYSTEM capture process.
      // Resolve its interactive user through WTS; user-mode uses its own SID
      // [ds5-ms-wts-active-20261107] [ds5-ms-wts-query-20261107]
      // [ds5-ms-token-user-20261107].
      identity.system = platf::is_running_as_system();
      HANDLE token = nullptr;
      if (identity.system) {
        token = platf::retrieve_interactive_users_token(false);
        if (!token) {
          // A service can start before an interactive user logs on. In that state
          // the DACL intentionally contains only SYSTEM and Administrators.
          identity.sid.clear();
          return true;
        }
      }
      else if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
      }

      const bool ok = sid_from_token(token, identity.sid);
      CloseHandle(token);
      return ok;
    }

    bool
    make_security_material(security_material_t &material,
      const user_identity_t &identity,
      const char *file_kind,
      bool local_token) {
      if (!make_well_known_sid(WinLocalSystemSid, material.system_sid_storage, material.system_sid, file_kind) ||
          !make_well_known_sid(WinBuiltinAdministratorsSid,
            material.administrators_sid_storage,
            material.administrators_sid, file_kind)) {
        return false;
      }
      if (!identity.sid.empty()) {
        material.user_sid_storage = identity.sid;
        material.user_sid = material.user_sid_storage.data();
      }

      std::vector<EXPLICIT_ACCESSW> entries;
      const auto add_entry = [&entries](PSID sid, DWORD permissions, ACCESS_MODE access_mode = SET_ACCESS) {
        EXPLICIT_ACCESSW entry {};
        entry.grfAccessPermissions = permissions;
        entry.grfAccessMode = access_mode;
        entry.grfInheritance = NO_INHERITANCE;
        entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        entry.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
        entries.push_back(entry);
      };
      add_entry(material.system_sid, GENERIC_ALL);
      add_entry(material.administrators_sid, GENERIC_READ);
      if (material.user_sid && !EqualSid(material.user_sid, material.administrators_sid)) {
        // A non-SYSTEM publisher must be able to atomically rename its own
        // local token, and later replace that file. DELETE on the file is the
        // narrow permission needed for both operations; it does not allow
        // writing token contents or modifying the DACL. Do not grant this to
        // an interactive user when a SYSTEM service publishes the token, or
        // to other restricted files written through this helper.
        const DWORD user_permissions = GENERIC_READ | (local_token && !identity.system ? DELETE : 0);
        add_entry(material.user_sid, user_permissions);
      }
      if (local_token && !identity.system) {
        // S-1-3-4 is the OWNER RIGHTS trustee. The ACE suppresses the file
        // owner's implicit WRITE_DAC grant while leaving its explicit narrow
        // read/delete permissions intact.
        material.owner_rights_sid_storage.resize(GetSidLengthRequired(1));
        material.owner_rights_sid = material.owner_rights_sid_storage.data();
        SID_IDENTIFIER_AUTHORITY creator_authority { { 0, 0, 0, 0, 0, 3 } };
        if (!InitializeSid(material.owner_rights_sid, &creator_authority, 1)) {
          const auto error = GetLastError();
          log_win32_failure(file_kind, "InitializeSid(OWNER RIGHTS)", error);
          return false;
        }
        *GetSidSubAuthority(material.owner_rights_sid, 0) = 4;
        if (!IsValidSid(material.owner_rights_sid)) {
          log_win32_failure(file_kind, "InitializeSid(OWNER RIGHTS)", ERROR_INVALID_SID);
          return false;
        }
        // Making the publisher the explicit owner avoids Administrators
        // becoming owner for elevated processes. OWNER RIGHTS suppresses the
        // usual implicit WRITE_DAC owner right, keeping the file ACL immutable
        // to the publisher while leaving its explicit read/delete ACE intact.
        add_entry(material.owner_rights_sid, WRITE_DAC, DENY_ACCESS);
      }

      const auto acl_error = SetEntriesInAclW(static_cast<ULONG>(entries.size()), entries.data(), nullptr, &material.acl);
      if (acl_error != ERROR_SUCCESS) {
        log_win32_failure(file_kind, "SetEntriesInAclW", acl_error);
        return false;
      }

      material.descriptor = LocalAlloc(LPTR, SECURITY_DESCRIPTOR_MIN_LENGTH);
      if (!material.descriptor) {
        const auto error = GetLastError();
        log_win32_failure(file_kind, "LocalAlloc(security descriptor)", error);
        return false;
      }
      if (!InitializeSecurityDescriptor(material.descriptor, SECURITY_DESCRIPTOR_REVISION)) {
        const auto error = GetLastError();
        log_win32_failure(file_kind, "InitializeSecurityDescriptor", error);
        return false;
      }
      if (!SetSecurityDescriptorDacl(material.descriptor, TRUE, material.acl, FALSE)) {
        const auto error = GetLastError();
        log_win32_failure(file_kind, "SetSecurityDescriptorDacl", error);
        return false;
      }

      if (!SetSecurityDescriptorControl(material.descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) {
        const auto error = GetLastError();
        log_win32_failure(file_kind, "SetSecurityDescriptorControl", error);
        return false;
      }
      if (local_token && !identity.system) {
        // Elevated interactive processes often have BUILTIN\\Administrators
        // as their default file owner. Pin new portable token files to the
        // actual TokenUser SID so this same publisher can safely rotate them.
        if (!material.user_sid || !SetSecurityDescriptorOwner(material.descriptor, material.user_sid, FALSE)) {
          const auto error = GetLastError();
          log_win32_failure(file_kind, "SetSecurityDescriptorOwner", error);
          return false;
        }
      }
      return true;
    }

    enum class local_token_target_t {
      missing,
      trusted_existing,
      rejected,
    };

    local_token_target_t
    inspect_local_token_target(const std::filesystem::path &path, const user_identity_t &identity, const char *file_kind) {
      // Do not follow a final reparse point. A missing destination is handled
      // separately so publication can use a no-replace move and fail safely
      // if another file appears after this check.
      const auto handle = CreateFileW(path.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
      if (handle == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND) return local_token_target_t::missing;
        log_win32_failure(file_kind, "InspectExistingTarget(CreateFileW)", error);
        return local_token_target_t::rejected;
      }
      const auto close = util::fail_guard([&] { CloseHandle(handle); });

      BY_HANDLE_FILE_INFORMATION info {};
      if (!GetFileInformationByHandle(handle, &info)) {
        const auto error = GetLastError();
        log_win32_failure(file_kind, "InspectExistingTarget(GetFileInformationByHandle)", error);
        return local_token_target_t::rejected;
      }
      if (GetFileType(handle) != FILE_TYPE_DISK || info.nNumberOfLinks != 1 || info.dwFileAttributes == INVALID_FILE_ATTRIBUTES ||
          (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        log_win32_failure(file_kind, "InspectExistingTarget(file type)", ERROR_INVALID_DATA);
        return local_token_target_t::rejected;
      }

      PSID owner = nullptr;
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      const auto owner_result = GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
        &owner, nullptr, nullptr, nullptr, &descriptor);
      const auto release = util::fail_guard([&] { if (descriptor) LocalFree(descriptor); });
      if (owner_result != ERROR_SUCCESS || !owner) {
        log_win32_failure(file_kind, "InspectExistingTarget(GetSecurityInfo)", owner_result);
        return local_token_target_t::rejected;
      }

      // This preflight is intentionally limited to portable (non-SYSTEM)
      // publication. Its path-based owner check is not atomic with MoveFileExW;
      // the config directory must remain trusted against concurrent writers.
      // The SYSTEM publication path keeps its existing service semantics.
      if (identity.sid.empty() || !IsValidSid(owner) || !EqualSid(owner, const_cast<BYTE *>(identity.sid.data()))) {
        log_win32_failure(file_kind, "InspectExistingTarget(owner)", ERROR_ACCESS_DENIED);
        return local_token_target_t::rejected;
      }
      return local_token_target_t::trusted_existing;
    }

    bool
    has_administrators_owner(const std::filesystem::path &path, PSID administrators) {
      // Diagnostic only: this handle is not evidence of an authorized migration.
      // Do not follow a final reparse point or read the old credential.
      const auto handle = CreateFileW(path.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (handle == INVALID_HANDLE_VALUE) return false;
      const auto close = util::fail_guard([&] { CloseHandle(handle); });
      BY_HANDLE_FILE_INFORMATION info {};
      if (!GetFileInformationByHandle(handle, &info) || info.nNumberOfLinks != 1 ||
          (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) return false;
      PSID owner = nullptr;
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      const auto result = GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
        &owner, nullptr, nullptr, nullptr, &descriptor);
      const auto release = util::fail_guard([&] { if (descriptor) LocalFree(descriptor); });
      return result == ERROR_SUCCESS && owner && EqualSid(owner, administrators);
    }

    bool
    write_token_file(const std::filesystem::path &path, std::string_view token, const user_identity_t &identity, bool local_token = false) {
      const auto file_kind = local_token ? "local Web UI token" : "restricted Web UI file";
      security_material_t material;
      if (!make_security_material(material, identity, file_kind, local_token)) {
        return false;
      }
      if (token.size() > (std::numeric_limits<DWORD>::max)()) {
        log_win32_failure(file_kind, "WriteFile(size)", ERROR_FILE_TOO_LARGE);
        return false;
      }

      bool replace_existing = true;
      if (local_token && !identity.system) {
        const auto target = inspect_local_token_target(path, identity, file_kind);
        if (target == local_token_target_t::rejected) return false;
        // For a genuinely absent target, do not replace a file that races us
        // into the destination after inspection. Existing-file owner checks
        // remain a path-based check and cannot be made atomic with MoveFileExW.
        replace_existing = target == local_token_target_t::trusted_existing;
      }

      SECURITY_ATTRIBUTES attributes {
        sizeof(SECURITY_ATTRIBUTES),
        material.descriptor,
        FALSE,
      };
      const auto temporary = temporary_path(path);
      const auto handle = CreateFileW(temporary.c_str(),
        GENERIC_WRITE,
        0,
        &attributes,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
      if (handle == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        log_win32_failure(file_kind, "CreateFileW(temp)", error);
        return false;
      }

      DWORD written = 0;
      bool ok = false;
      if (!WriteFile(handle, token.data(), static_cast<DWORD>(token.size()), &written, nullptr)) {
        const auto error = GetLastError();
        log_win32_failure(file_kind, "WriteFile", error);
      } else if (written != token.size()) {
        // A successful short write has no meaningful GetLastError value.
        BOOST_LOG(error) << "Could not publish " << file_kind << ": stage=WriteFile reason=short_write";
      } else if (!FlushFileBuffers(handle)) {
        const auto error = GetLastError();
        log_win32_failure(file_kind, "FlushFileBuffers", error);
      } else {
        ok = true;
      }
      if (!CloseHandle(handle)) {
        const auto error = GetLastError();
        log_win32_failure(file_kind, "CloseHandle(temp)", error);
        ok = false;
      }
      if (ok) {
        const DWORD move_flags = MOVEFILE_WRITE_THROUGH | (replace_existing ? MOVEFILE_REPLACE_EXISTING : 0);
        if (MoveFileExW(temporary.c_str(), path.c_str(), move_flags)) return true;
        const auto error = GetLastError();
        log_win32_failure(file_kind, "MoveFileExW", error);
        if (local_token && error == ERROR_ACCESS_DENIED && has_administrators_owner(path, material.administrators_sid)) {
          BOOST_LOG(warning) << "Local Web UI token publication blocked: possible administrator-owned leftover; "
                             << "use approved installation maintenance to verify the exact target. Previous token remains disabled.";
        }
      }
      if (!DeleteFileW(temporary.c_str())) {
        const auto error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND) log_win32_failure(file_kind, "DeleteFileW(temp)", error);
      }
      return false;
    }
#else
    bool
    write_token_file(const std::filesystem::path &path, const std::string &token) {
      const auto temporary = temporary_path(path);
      {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) return false;
        output.write(token.data(), static_cast<std::streamsize>(token.size()));
        output.flush();
        if (!output) {
          std::error_code ignored;
          std::filesystem::remove(temporary, ignored);
          return false;
        }
      }

      std::error_code permission_error;
      std::filesystem::permissions(temporary,
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace,
        permission_error);
      if (permission_error) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return false;
      }

      std::error_code rename_error;
      std::filesystem::rename(temporary, path, rename_error);
      if (rename_error) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return false;
      }
      return ::chmod(path.c_str(), S_IRUSR | S_IWUSR) == 0;
    }
#endif
  }  // namespace

#ifdef _WIN32
  namespace {
    bool
    same_identity(const user_identity_t &left, const user_identity_t &right) {
      return left.system == right.system && left.sid == right.sid;
    }

    bool
    rotate_token_locked(const user_identity_t &identity) {
      const auto random = crypto::rand(token_bytes);
      if (random.size() != token_bytes) return false;
      const auto token = util::hex_vec(random);
      const auto path = token_path();
      std::error_code directory_error;
      std::filesystem::create_directories(path.parent_path(), directory_error);
      if (directory_error) {
        log_win32_failure("local Web UI token", "create_directories", directory_error.value());
        return false;
      }
      if (!write_token_file(path, token, identity, true)) return false;
      current_identity = identity;
      current_token = token;
      return true;
    }

    void
    refresh_user_identity() {
      user_identity_t identity;
      if (!query_user_identity(identity)) {
        std::lock_guard lock(token_mutex);
        current_token.clear();
        BOOST_LOG(error) << "Could not determine the Windows token file user; local API access is disabled";
        return;
      }

      std::lock_guard lock(token_mutex);
      if (!current_token.empty() && same_identity(identity, current_identity)) {
        return;
      }
      current_token.clear();
      const auto now = std::chrono::steady_clock::now();
      if (now < next_rotation_attempt) return;
      if (!rotate_token_locked(identity)) {
        next_rotation_attempt = now + rotation_retry_delay;
        BOOST_LOG(error) << "Could not rotate the local Web UI token after the interactive user changed";
      } else {
        next_rotation_attempt = {};
      }
    }
  }  // namespace
#endif

  bool
  initialize() {
    std::lock_guard lock(token_mutex);
#ifdef _WIN32
    user_identity_t identity;
    if (!query_user_identity(identity)) {
      current_token.clear();
      BOOST_LOG(error) << "Could not determine the Windows token file user";
      return false;
    }
#endif
    const auto random = crypto::rand(token_bytes);
    if (random.size() != token_bytes) {
      current_token.clear();
      BOOST_LOG(error) << "Could not generate the local Web UI token";
      return false;
    }

    const auto token = util::hex_vec(random);
    const auto path = token_path();
    std::error_code directory_error;
    std::filesystem::create_directories(path.parent_path(), directory_error);
#ifdef _WIN32
    if (directory_error) log_win32_failure("local Web UI token", "create_directories", directory_error.value());
    const bool published = !directory_error && write_token_file(path, token, identity, true);
#else
    const bool published = !directory_error && write_token_file(path, token);
#endif
    if (!published) {
      current_token.clear();
      BOOST_LOG(error) << "Could not publish the local Web UI token file";
      return false;
    }

    current_token = token;
#ifdef _WIN32
    current_identity = std::move(identity);
    next_rotation_attempt = {};
#endif
    return true;
  }

  bool
  write_restricted_file(const std::filesystem::path &path, const std::string_view contents) {
    if (path.empty()) return false;
#ifdef _WIN32
    user_identity_t identity;
    if (!query_user_identity(identity)) return false;
    return write_token_file(path, contents, identity);
#else
    return write_token_file(path, std::string { contents });
#endif
  }

  void
  start_monitor() {
#ifdef _WIN32
    std::lock_guard lock(monitor_mutex);
    if (monitor_thread.joinable()) return;
    monitor_stop = false;
    monitor_thread = std::thread([] {
      std::unique_lock lock(monitor_mutex);
      while (!monitor_condition.wait_for(lock, std::chrono::seconds(3), [] { return monitor_stop; })) {
        lock.unlock();
        refresh_user_identity();
        lock.lock();
      }
    });
#endif
  }

  void
  stop_monitor() {
#ifdef _WIN32
    {
      std::lock_guard lock(monitor_mutex);
      monitor_stop = true;
    }
    monitor_condition.notify_all();
    if (monitor_thread.joinable()) monitor_thread.join();
#endif
  }

  bool
  matches(const std::string_view candidate) {
    std::lock_guard lock(token_mutex);
    return !current_token.empty() && candidate.size() == current_token.size() &&
           CRYPTO_memcmp(candidate.data(), current_token.data(), current_token.size()) == 0;
  }
}  // namespace confighttp::local_auth_token
