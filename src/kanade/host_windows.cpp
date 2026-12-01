#ifdef _WIN32

#include "host_windows.h"
#include "host_protocol.h"
#include <openssl/evp.h>
#include <openssl/rand.h>

#ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <sddl.h>
#include <wincrypt.h>
#include <winhttp.h>

#include <chrono>
#include <memory>
#include <vector>

namespace kanade::host_connector::win {
  std::string computer_label() {
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1] {};
    DWORD length = MAX_COMPUTERNAME_LENGTH + 1;
    if (!GetComputerNameW(name, &length)) return "Foundation Sunshine";
    std::string label;
    for (DWORD i = 0; i < length; ++i) {
      const auto c = name[i];
      label += (c < 128 && protocol::segment(std::string(1, static_cast<char>(c)))) ? static_cast<char>(c) : '-';
    }
    if (label.find_first_not_of("-_") == std::string::npos) return "Foundation Sunshine";
    return label;
  }

  namespace {
    using protocol::json;
    constexpr DWORD max_payload = 128 * 1024;
#ifdef KANADE_HOST_SMOKE_REGISTRY
    constexpr wchar_t registry_path[] = L"Software\\FoundationSunshineTests\\KanadeHostSmoke\\v1";
#else
    constexpr wchar_t registry_path[] = L"Software\\FoundationSunshine\\KanadeHost\\v1";
#endif

    struct Http {
      HINTERNET value;
      ~Http() { if (value) WinHttpCloseHandle(value); }
    };
    struct Key {
      HKEY value = nullptr;
      ~Key() { if (value) RegCloseKey(value); }
    };
    struct Blob {
      DATA_BLOB value {};
      ~Blob() {
        if (value.pbData) {
          SecureZeroMemory(value.pbData, value.cbData);
          LocalFree(value.pbData);
        }
      }
    };

    template<class Char>
    struct ScrubString {
      std::basic_string<Char> &text;
      ~ScrubString() { SecureZeroMemory(text.data(), text.size() * sizeof(Char)); }
    };

    void open_principal(Key &key, REGSAM access) {
      // Resolve the Core process token explicitly. RegOpenCurrentUser may
      // fall back to .DEFAULT when the current profile is not loaded.
      struct Token {
        HANDLE value = nullptr;
        ~Token() { if (value) CloseHandle(value); }
      } token;
      if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value)) throw "identity_unavailable";
      alignas(TOKEN_USER) BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE] {};
      DWORD used = 0;
      if (!GetTokenInformation(token.value, TokenUser, buffer, sizeof(buffer), &used)) throw "identity_unavailable";
      LPWSTR raw_sid = nullptr;
      if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(buffer)->User.Sid, &raw_sid)) throw "identity_unavailable";
      const auto result = RegOpenKeyExW(HKEY_USERS, raw_sid, 0, access, &key.value);
      LocalFree(raw_sid);
      if (result != ERROR_SUCCESS) throw "identity_unavailable";
    }

    std::wstring value_name(const std::string &origin) {
      std::array<unsigned char, 32> digest {};
      unsigned size = 0;
      if (!EVP_Digest(origin.data(), origin.size(), digest.data(), &size, EVP_sha256(), nullptr) || size != digest.size()) throw "identity_unavailable";
      std::wstring name;
      for (unsigned char c : digest) {
        name += L"0123456789abcdef"[c >> 4];
        name += L"0123456789abcdef"[c & 15];
      }
      return name;
    }

    DATA_BLOB bytes(const void *data, DWORD size) {
      return {size, const_cast<BYTE *>(static_cast<const BYTE *>(data))};
    }

    using Pkey = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
    Pkey key(const Identity &identity) {
      Pkey p(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, identity.seed.data(), identity.seed.size()), EVP_PKEY_free);
      if (!p) throw "crypto_unavailable";
      return p;
    }

    template<std::size_t N>
    std::string base64(const std::array<unsigned char, N> &input) {
      std::array<unsigned char, 4 * ((N + 2) / 3) + 1> out {};
      struct Scrub { decltype(out) &data; ~Scrub() { SecureZeroMemory(data.data(), data.size()); } } scrub {out};
      const auto n = EVP_EncodeBlock(out.data(), input.data(), static_cast<int>(N));
      if (n <= 0) throw "crypto_unavailable";
      return {reinterpret_cast<const char *>(out.data()), static_cast<std::size_t>(n)};
    }

    void parse_id(const json &record, const char *field, std::string &dest) {
      dest = record.at(field).get<std::string>();
      if (!dest.empty() && !protocol::segment(dest)) throw "identity_corrupt";
    }

    // Bound nesting as well as bytes (upstream JSON is untrusted).
    json parse(const std::string &text) {
      return json::parse(text, [](int depth, json::parse_event_t, json &) {
        if (depth > 16) throw "invalid_response";
        return true;
      }, false);
    }
  }

  Identity::~Identity() { SecureZeroMemory(seed.data(), seed.size()); }

  void generate(Identity &identity) {
    if (RAND_priv_bytes(identity.seed.data(), static_cast<int>(identity.seed.size())) != 1) throw "crypto_unavailable";
  }

  std::string public_key(const Identity &identity) {
    std::array<unsigned char, 32> raw {};
    auto size = raw.size();
    if (!EVP_PKEY_get_raw_public_key(key(identity).get(), raw.data(), &size) || size != raw.size()) throw "crypto_unavailable";
    return base64(raw);
  }

  std::string seed_base64(const Identity &identity) { return base64(identity.seed); }

  std::string random_uuid() {
    std::array<unsigned char, 16> bytes {};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) throw "crypto_unavailable";
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    std::string result;
    result.reserve(36);
    constexpr char hex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < bytes.size(); ++i) {
      if (i == 4 || i == 6 || i == 8 || i == 10) result += '-';
      result += hex[bytes[i] >> 4];
      result += hex[bytes[i] & 0x0f];
    }
    return result;
  }

  std::string candidate_endpoint(std::string_view origin) {
    const auto scheme = origin.starts_with("https://") ? 8u : origin.starts_with("http://") ? 7u : 0u;
    if (!scheme) throw "invalid_origin";
    const auto authority = origin.substr(scheme);
    if (authority.empty() || authority.find_first_of("/\\?#@[] \t\r\n") != std::string_view::npos ||
        authority.find('\0') != std::string_view::npos) throw "transport_route_unavailable";
    const auto colon = authority.find(':');
    const std::string host(authority.substr(0, colon));
    const std::string service(colon == std::string_view::npos ? (scheme == 8 ? "443" : "80") : authority.substr(colon + 1));
    if (host.empty() || service.empty() || service.find_first_not_of("0123456789") != std::string::npos) throw "invalid_origin";
    WSADATA data {};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw "network_unavailable";
    struct Winsock { ~Winsock() { WSACleanup(); } } winsock;
    struct Socket { SOCKET value; ~Socket() { if (value != INVALID_SOCKET) closesocket(value); } };
    addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_NUMERICSERV;
    addrinfo *list = nullptr;
    if (getaddrinfo(host.c_str(), service.c_str(), &hints, &list) != 0) throw "transport_route_unavailable";
    std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> addresses(list, freeaddrinfo);
    for (auto *a = list; a; a = a->ai_next) {
      // UDP connect selects a route without transmitting a datagram.
      Socket route {socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)};
      if (route.value == INVALID_SOCKET || connect(route.value, a->ai_addr, static_cast<int>(a->ai_addrlen)) != 0) continue;
      sockaddr_in local {};
      int len = sizeof(local);
      if (getsockname(route.value, reinterpret_cast<sockaddr *>(&local), &len) != 0) continue;
      const auto ip = ntohl(local.sin_addr.s_addr);
      const auto mask = (ip & 0xff000000u) == 0x0a000000u ? 0xff000000u :
        (ip & 0xfff00000u) == 0xac100000u ? 0xfff00000u :
        (ip & 0xffff0000u) == 0xc0a80000u ? 0xffff0000u :
        (ip & 0xffc00000u) == 0x64400000u ? 0xffc00000u : 0u;
      if (!mask || (ip & ~mask) == 0 || (ip & ~mask) == ~mask) continue;
      char address[INET_ADDRSTRLEN] {};
      if (!InetNtopA(AF_INET, &local.sin_addr, address, sizeof(address))) continue;
      for (unsigned attempt = 0; attempt < 16; ++attempt) {
        std::uint16_t random = 0;
        if (RAND_bytes(reinterpret_cast<unsigned char *>(&random), sizeof(random)) != 1) throw "crypto_unavailable";
        const auto port = static_cast<std::uint16_t>(49152u + (random & 0x3fffu));
        Socket probe {socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)};
        const BOOL exclusive = TRUE;
        if (probe.value == INVALID_SOCKET || setsockopt(probe.value, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
            reinterpret_cast<const char *>(&exclusive), sizeof(exclusive)) != 0) continue;
        local.sin_port = htons(port);
        // Availability is advisory: the socket must be released before the
        // sidecar binds. A competing bind must fail in the sidecar, not retry.
        if (bind(probe.value, reinterpret_cast<const sockaddr *>(&local), sizeof(local)) == 0)
          return std::string(address) + ":" + std::to_string(port);
      }
    }
    throw "transport_route_unavailable";
  }

  std::string sign(const Identity &identity, std::string_view message) {
    auto p = key(identity);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    std::array<unsigned char, 64> sig {};
    auto size = sig.size();
    if (!ctx || !EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, p.get()) ||
        !EVP_DigestSign(ctx.get(), sig.data(), &size, reinterpret_cast<const unsigned char *>(message.data()), message.size()) ||
        size != sig.size()) throw "crypto_unavailable";
    return base64(sig);
  }

  std::optional<Identity> load(const std::string &origin) {
    Key principal;
    open_principal(principal, KEY_READ);
    std::vector<BYTE> sealed(8192);
    DWORD length = static_cast<DWORD>(sealed.size());
    auto result = RegGetValueW(principal.value, registry_path, value_name(origin).c_str(), RRF_RT_REG_BINARY,
                              nullptr, sealed.data(), &length);
    if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND) return std::nullopt;
    if (result != ERROR_SUCCESS || !length) throw "identity_corrupt";
    auto blob = bytes(sealed.data(), length);
    auto entropy = bytes(origin.data(), static_cast<DWORD>(origin.size()));
    Blob unsealed;
    if (!CryptUnprotectData(&blob, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &unsealed.value) ||
        unsealed.value.cbData <= 32 || unsealed.value.cbData > 4096) throw "identity_corrupt";
    Identity identity;
    std::copy_n(unsealed.value.pbData, identity.seed.size(), identity.seed.begin());
    const auto *begin = reinterpret_cast<const char *>(unsealed.value.pbData + identity.seed.size());
    const auto record = json::parse(begin, begin + unsealed.value.cbData - identity.seed.size(), nullptr, false);
    if (!record.is_object() || record.value("origin", "") != origin || record.value("version", 0) != 1) throw "identity_corrupt";
    parse_id(record, "installation", identity.installation);
    parse_id(record, "user", identity.user);
    parse_id(record, "host", identity.host);
    if (identity.installation.empty() != identity.user.empty() || (identity.installation.empty() && !identity.host.empty())) throw "identity_corrupt";
    return identity;
  }

  namespace {
    struct IdentityLock {
      HANDLE value = nullptr;
      bool held = false;
      explicit IdentityLock(const std::wstring &name) {
        value = CreateMutexW(nullptr, FALSE, (L"Global\\FoundationSunshine.KanadeHost." + name).c_str());
        const auto waited = value ? WaitForSingleObject(value, 1000) : WAIT_FAILED;
        held = waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED;
        if (!held) {
          if (value) CloseHandle(value);
          throw "identity_unavailable";
        }
      }
      ~IdentityLock() { if (held) ReleaseMutex(value); if (value) CloseHandle(value); }
    };
  }

  void save(const std::string &origin, const Identity &identity) {
    // Serialize the read/check/write across Core instances.
    const auto name = value_name(origin);
    IdentityLock lock(name);
    const auto current = load(origin);
    if (!current && !identity.installation.empty()) throw "identity_conflict";
    if (current && (current->seed != identity.seed ||
        (!current->installation.empty() && (current->installation != identity.installation || current->user != identity.user)) ||
        (!current->host.empty() && current->host != identity.host))) throw "identity_conflict";

    const auto record = json {{"origin", origin}, {"version", 1}, {"installation", identity.installation},
                              {"user", identity.user}, {"host", identity.host}}.dump();
    std::vector<BYTE> plain;
    plain.reserve(identity.seed.size() + record.size());
    plain.insert(plain.end(), identity.seed.begin(), identity.seed.end());
    plain.insert(plain.end(), record.begin(), record.end());
    auto raw = bytes(plain.data(), static_cast<DWORD>(plain.size()));
    auto entropy = bytes(origin.data(), static_cast<DWORD>(origin.size()));
    Blob sealed;
    const auto encrypted = CryptProtectData(&raw, L"Foundation Kanade host identity v1", &entropy, nullptr, nullptr,
                                            CRYPTPROTECT_UI_FORBIDDEN, &sealed.value);
    SecureZeroMemory(plain.data(), plain.size());
    if (!encrypted) throw "identity_unavailable";
    Key principal, app;
    open_principal(principal, KEY_CREATE_SUB_KEY);
    if (RegCreateKeyExW(principal.value, registry_path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &app.value, nullptr) != ERROR_SUCCESS ||
        RegSetValueExW(app.value, name.c_str(), 0, REG_BINARY, sealed.value.pbData, sealed.value.cbData) != ERROR_SUCCESS) throw "identity_unavailable";
  }

  void remove(const std::string &origin, const Identity &identity) {
    const auto name = value_name(origin);
    IdentityLock lock(name);
    const auto current = load(origin);
    if (!current || current->seed != identity.seed || current->installation != identity.installation) return;
    Key principal, app;
    open_principal(principal, KEY_READ);
    const auto opened = RegOpenKeyExW(principal.value, registry_path, 0, KEY_SET_VALUE, &app.value);
    if (opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND) return;
    if (opened != ERROR_SUCCESS) throw "identity_unavailable";
    const auto removed = RegDeleteValueW(app.value, name.c_str());
    if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND) throw "identity_unavailable";
  }

  Reply request(const std::string &origin, Endpoint endpoint, const std::string &id, const json &body,
                const std::string &token, const std::function<void()> &before_send) {
    std::wstring path;
    const wchar_t *verb = L"POST";
    if (!id.empty() && !protocol::segment(id)) throw "invalid_id";
    const std::wstring wide_id(id.begin(), id.end());
    switch (endpoint) {
      case Endpoint::grant: path = L"/v1/device-grants"; break;
      case Endpoint::grant_poll: path = L"/v1/device-grants/poll"; break;
      case Endpoint::logout: verb = L"DELETE"; path = L"/v1/installations/self"; break;
      case Endpoint::challenge: path = L"/v1/auth/device-challenge"; break;
      case Endpoint::token: path = L"/v1/auth/device-token"; break;
      case Endpoint::register_host: path = L"/v1/hosts"; break;
      case Endpoint::heartbeat: path = L"/v1/installations/heartbeat"; break;
      case Endpoint::requests: verb = L"GET"; path = L"/v1/hosts/" + wide_id + L"/pair-requests?state=pending"; break;
      case Endpoint::decision: path = L"/v1/pair-requests/" + wide_id + L"/decision"; break;
      case Endpoint::rotate: path = L"/v1/hosts/" + wide_id + L"/code:rotate"; break;
      case Endpoint::password: verb = L"PUT"; path = L"/v1/hosts/" + wide_id + L"/add-password"; break;
      case Endpoint::read_session: verb = L"GET"; path = L"/v1/sessions/" + wide_id; break;
      case Endpoint::current_session: verb = L"GET"; path = L"/v1/sessions/current"; break;
      case Endpoint::accept_session: path = L"/v1/sessions/" + wide_id + L"/accept"; break;
      case Endpoint::activate_session: path = L"/v1/sessions/" + wide_id + L"/activate"; break;
      case Endpoint::renew_session: path = L"/v1/sessions/" + wide_id + L"/renew"; break;
      case Endpoint::close_session: verb = L"DELETE"; path = L"/v1/sessions/" + wide_id; break;
      case Endpoint::transport_endpoint_get: verb = L"GET"; path = L"/v1/sessions/" + wide_id + L"/transport-endpoint"; break;
      case Endpoint::transport_endpoint_post: path = L"/v1/sessions/" + wide_id + L"/transport-endpoint"; break;
    }
    const bool tls = origin.starts_with("https://");
    const auto authority = std::string_view(origin).substr(tls ? 8 : 7);
    // Config has strictly validated the origin, including IPv6 and port bounds.
    const auto colon = authority.front() == '[' ? authority.find(':', authority.find(']')) : authority.find(':');
    const auto hostname = authority.substr(0, colon);
    const std::wstring host(hostname.begin(), hostname.end());
    const auto port = colon == std::string_view::npos ? (tls ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT) :
      static_cast<INTERNET_PORT>(std::stoi(std::string(authority.substr(colon + 1))));
    Http session {WinHttpOpen(L"FoundationSunshine-Kanade/1", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.value || !WinHttpSetTimeouts(session.value, 2000, 2000, 2000, 2000)) throw "network_unavailable";
    Http connection {WinHttpConnect(session.value, host.c_str(), port, 0)};
    if (!connection.value) throw "network_unavailable";
    Http req {WinHttpOpenRequest(connection.value, verb, path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 tls ? WINHTTP_FLAG_SECURE : 0)};
    if (!req.value) throw "network_unavailable";
    DWORD flags = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!WinHttpSetOption(req.value, WINHTTP_OPTION_DISABLE_FEATURE, &flags, sizeof(flags))) throw "network_unavailable";
    const bool get = endpoint == Endpoint::requests || endpoint == Endpoint::current_session || endpoint == Endpoint::read_session || endpoint == Endpoint::transport_endpoint_get;
    std::string payload = get || endpoint == Endpoint::logout || endpoint == Endpoint::close_session ? std::string {} : body.dump();
    ScrubString<char> scrub_payload {payload};
    if (payload.size() > 4096 || (!token.empty() && !protocol::segment(token, 1024))) throw "invalid_input";
    std::wstring headers = L"Accept: application/json\r\nContent-Type: application/json\r\n";
    ScrubString<wchar_t> scrub_headers {headers};
    if (!token.empty()) {
      headers.reserve(headers.size() + token.size() + 32);
      headers += L"Authorization: Bearer ";
      headers.append(token.begin(), token.end());
      headers += L"\r\n";
    }
    before_send();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    const auto len = static_cast<DWORD>(payload.size());
    if (!WinHttpSendRequest(req.value, headers.c_str(), static_cast<DWORD>(headers.size()), len ? payload.data() : nullptr, len, len, 0) ||
        !WinHttpReceiveResponse(req.value, nullptr)) throw "network_unavailable";
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(req.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) throw "invalid_response";
    const bool api_error = status == 401 || status == 404 || (endpoint == Endpoint::grant && status == 409) ||
      (endpoint == Endpoint::grant_poll && (status == 403 || status == 409 || status == 410));
    if (status == 204 || ((status < 200 || status >= 300) && !api_error)) return {status, json::object()};
    std::string response;
    ScrubString<char> scrub_response {response};
    char chunk[4096];
    for (;;) {
      if (std::chrono::steady_clock::now() > deadline) throw "network_unavailable";
      DWORD read = 0;
      if (!WinHttpReadData(req.value, chunk, sizeof(chunk), &read)) throw "network_unavailable";
      if (!read) break;
      if (response.size() + read > max_payload) throw "invalid_response";
      response.append(chunk, read);
    }
    if (api_error) {
      // Only structured API errors are allowed to discard a stored identity.
      try { return {status, parse(response)}; }
      catch (...) { return {status, json::object()}; }
    }
    auto document = response.empty() ? json::object() : parse(response);
    if (!document.is_object()) throw "invalid_response";
    return {status, std::move(document)};
  }
}

#endif
