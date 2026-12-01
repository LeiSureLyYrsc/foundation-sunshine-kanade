/**
 * @file tools/sunshine_tray.cpp
 * @brief Small per-user Windows tray entry point for the Core Web UI.
 *
 * This process deliberately has no dependency on the optional desktop Panel,
 * WebView2, Rust, or the Sunshine host runtime. It is started in the signed-in
 * user's session by the service wrapper (or by a standalone Core instance).
 */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <strsafe.h>
#include <winsvc.h>

#include <iterator>
#include <string>
#include <string_view>
#include <vector>
#include <memory>
#include <type_traits>

#include "src/tray/webui_port.h"
#include "sunshinesvc_state.h"

namespace {
  constexpr UINT tray_callback_message = WM_APP + 1;
  constexpr UINT open_webui_command = 1001;
  constexpr UINT about_command = 1002;
  constexpr UINT exit_tray_command = 1003;
  constexpr UINT stop_service_command = 1004;
  constexpr UINT_PTR icon_retry_timer = 1;
  const UINT taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
  bool service_mode = false;
  constexpr UINT tray_icon_id = 1;
  constexpr auto deliberate_exit_code = sunshinesvc::GUI_AGENT_DELIBERATE_QUIT_EXIT_CODE;
  constexpr wchar_t window_class_name[] = L"FoundationSunshineCoreTray";
  NOTIFYICONDATAW tray_icon {};

  void register_icon(HWND window) {
    if (!Shell_NotifyIconW(NIM_ADD, &tray_icon)) {
      SetTimer(window, icon_retry_timer, 2000, nullptr);
      return;
    }
    KillTimer(window, icon_retry_timer);
    tray_icon.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &tray_icon);
  }

  std::wstring module_path() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    return path;
  }

  std::wstring long_path(const std::wstring &path) {
    std::wstring result(32768, L'\0');
    const DWORD n = GetLongPathNameW(path.c_str(), result.data(), static_cast<DWORD>(result.size()));
    if (!n || n >= result.size()) return {};
    result.resize(n);
    return result;
  }

  DWORD request_stop() {
    if (!service_mode) return ERROR_SERVICE_DOES_NOT_EXIST;
    using sc_handle = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, decltype(&CloseServiceHandle)>;
    sc_handle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), CloseServiceHandle);
    if (!manager) return GetLastError();
    sc_handle service(OpenServiceW(manager.get(), L"SunshineService", SERVICE_QUERY_CONFIG | SERVICE_STOP), CloseServiceHandle);
    if (!service) return GetLastError();
    DWORD bytes = 0;
    QueryServiceConfigW(service.get(), nullptr, 0, &bytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !bytes) return ERROR_INVALID_DATA;
    std::vector<BYTE> buffer(bytes);
    auto *config = reinterpret_cast<QUERY_SERVICE_CONFIGW *>(buffer.data());
    if (!QueryServiceConfigW(service.get(), config, bytes, &bytes)) return GetLastError();
    // Our installer registers a quoted absolute path, with no arguments. Never
    // interpret another installation's command line or stop it by name alone.
    std::wstring image(config->lpBinaryPathName);
    if (image.size() >= 2 && image.front() == L'"' && image.back() == L'"') image = image.substr(1, image.size() - 2);
    const auto self = module_path();
    const auto slash = self.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return ERROR_BAD_PATHNAME;
    const auto expected = long_path(self.substr(0, slash + 1) + L"sunshinesvc.exe");
    const auto actual = long_path(image);
    if (expected.empty() || actual.empty() || CompareStringOrdinal(actual.c_str(), -1, expected.c_str(), -1, TRUE) != CSTR_EQUAL) return ERROR_BAD_PATHNAME;
    SERVICE_STATUS status {};
    if (ControlService(service.get(), SERVICE_CONTROL_STOP, &status)) return ERROR_SUCCESS;
    return GetLastError();
  }

  std::wstring
  webui_url(std::uint16_t port) {
    return L"https://localhost:" + std::to_wstring(port);
  }

  bool
  is_chinese_ui() {
    return PRIMARYLANGID(LANGIDFROMLCID(GetUserDefaultUILanguage())) == LANG_CHINESE;
  }

  void offer_services_console(HWND owner, bool zh) {
    if (MessageBoxW(owner, zh ? L"服务尚未停止。是否以管理员身份打开 Windows 服务管理器？请核对 SunshineService 的程序路径，再手动停止服务。" :
          L"The service has not been stopped. Open Windows Services as administrator? Verify the SunshineService executable path before stopping it manually.",
          L"Foundation Sunshine", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES) return;

    // Elevate only Windows' own MMC and fixed Services snap-in, never the tray
    // (which may be portable) or a command supplied by the caller.
    wchar_t directory[MAX_PATH];
    const UINT n = GetSystemDirectoryW(directory, MAX_PATH);
    DWORD error = ERROR_BAD_PATHNAME;
    if (n && n < MAX_PATH) {
      const auto mmc = std::wstring(directory) + L"\\mmc.exe";
      const auto services = L"\"" + std::wstring(directory) + L"\\services.msc\"";
      SHELLEXECUTEINFOW launch {};
      launch.cbSize = sizeof(launch);
      launch.hwnd = owner;
      launch.lpVerb = L"runas";
      launch.lpFile = mmc.c_str();
      launch.lpParameters = services.c_str();
      launch.lpDirectory = directory;
      launch.nShow = SW_SHOWNORMAL;
      if (ShellExecuteExW(&launch)) return; // Only the management console was opened.
      error = GetLastError();
    }
    if (error != ERROR_CANCELLED) MessageBoxW(owner, zh ? L"无法打开 Windows 服务管理器。服务尚未停止。" : L"Could not open Windows Services. The service has not been stopped.", L"Foundation Sunshine", MB_OK | MB_ICONWARNING);
  }

  void
  show_menu(HWND window) {
    const bool chinese = is_chinese_ui();
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, open_webui_command, chinese ? L"打开 Sunshine 网页面板" : L"Open Sunshine Web UI");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (service_mode ? 0 : MF_GRAYED), stop_service_command,
      service_mode ? (chinese ? L"停止 Sunshine 服务…" : L"Stop Sunshine service…") :
                     (chinese ? L"独立运行（无服务）" : L"Standalone Core (no service)"));
    AppendMenuW(menu, MF_STRING, about_command, chinese ? L"关于 Foundation Sunshine" : L"About Foundation Sunshine");
    AppendMenuW(menu, MF_STRING, exit_tray_command, chinese ? L"退出托盘" : L"Exit tray");
    POINT cursor {};
    GetCursorPos(&cursor);
    SetForegroundWindow(window);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, cursor.x, cursor.y, 0, window, nullptr);
    PostMessageW(window, WM_NULL, 0, 0);
    DestroyMenu(menu);
  }

  void
  open_webui(HWND owner, std::uint16_t port) {
    const auto url = webui_url(port);
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (result <= 32) {
      const std::wstring message = std::wstring {
        is_chinese_ui() ? L"无法打开本地 Sunshine 网页面板。\n请确认 Core 正在运行：\n" : L"The local Sunshine Web UI could not be opened.\nMake sure Core is running:\n"
      } + url;
      MessageBoxW(owner, message.c_str(), L"Foundation Sunshine", MB_OK | MB_ICONWARNING);
    }
  }

  LRESULT CALLBACK
  window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (taskbar_created && message == taskbar_created) { register_icon(window); return 0; }
    if (message == WM_NCCREATE) {
      const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto *webui_port = reinterpret_cast<std::uint16_t *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    const auto port = webui_port == nullptr ? tray_webui_port::default_https_port : *webui_port;
    switch (message) {
      case WM_CREATE:
        tray_icon.cbSize = sizeof(tray_icon);
        tray_icon.hWnd = window;
        tray_icon.uID = tray_icon_id;
        tray_icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        tray_icon.uCallbackMessage = tray_callback_message;
        tray_icon.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        StringCchCopyW(tray_icon.szTip, std::size(tray_icon.szTip), L"Foundation Sunshine Core");
        register_icon(window);
        return 0;
      case WM_TIMER:
        if (wparam == icon_retry_timer) register_icon(window);
        return 0;
      case tray_callback_message:
        if (LOWORD(lparam) == NIN_SELECT || LOWORD(lparam) == NIN_KEYSELECT) {
          open_webui(window, port);
        }
        else if (LOWORD(lparam) == WM_CONTEXTMENU || LOWORD(lparam) == WM_RBUTTONUP) {
          show_menu(window);
        }
        return 0;
      case WM_COMMAND:
        switch (LOWORD(wparam)) {
          case open_webui_command:
            open_webui(window, port);
            return 0;
          case about_command:
            ShellExecuteW(window, L"open", L"https://github.com/AlkaidLab/foundation-sunshine", nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
          case exit_tray_command:
            if (!service_mode) {
              DestroyWindow(window);
              return 0;
            }
            [[fallthrough]];
          case stop_service_command: {
            if (!service_mode) return 0;
            const bool zh = is_chinese_ui();
            if (MessageBoxW(window, zh ? L"停止 Sunshine 服务会断开所有正在串流的客户端。是否继续？" : L"Stopping the Sunshine service disconnects all streaming clients. Continue?",
                  L"Foundation Sunshine", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES) return 0;
            const DWORD error = request_stop();
            if (error == ERROR_SUCCESS || error == ERROR_SERVICE_NOT_ACTIVE) DestroyWindow(window);
            else if (error == ERROR_ACCESS_DENIED) offer_services_console(window, zh);
            else {
              const auto message = zh ? L"无法验证或停止此安装的 Sunshine 服务。" : L"Could not verify or stop this installation's Sunshine service.";
              MessageBoxW(window, message, L"Foundation Sunshine", MB_OK | MB_ICONWARNING);
            }
            return 0;
          }
          default:
            break;
        }
        break;
      case WM_DESTROY:
        KillTimer(window, icon_retry_timer);
        Shell_NotifyIconW(NIM_DELETE, &tray_icon);
        PostQuitMessage(static_cast<int>(deliberate_exit_code));
        return 0;
      default:
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
  }
}  // namespace

int WINAPI
wWinMain(HINSTANCE instance, HINSTANCE, PWSTR command_line, int) {
  // Headless CI: exercise the actual compiled PE resource without opening a
  // window, touching the notification area or connecting to SCM.
  if (command_line && std::wstring_view(command_line) == L"--check-icon") {
    return FindResourceW(instance, MAKEINTRESOURCEW(1), RT_GROUP_ICON) && LoadIconW(instance, MAKEINTRESOURCEW(1)) ? 0 : ERROR_RESOURCE_DATA_NOT_FOUND;
  }
  constexpr std::wstring_view prefix = L"--webui-port=";
  std::wstring_view args { command_line ? command_line : L"" };
  constexpr std::wstring_view service_prefix = L"--service ";
  service_mode = args.starts_with(service_prefix);
  if (service_mode) args.remove_prefix(service_prefix.size());
  if (!args.starts_with(prefix)) return ERROR_INVALID_PARAMETER;
  const auto digits = args.substr(prefix.size());
  if (digits.empty() || digits.size() > 5 || digits.find_first_not_of(L"0123456789") != std::wstring_view::npos) return ERROR_INVALID_PARAMETER;
  const auto parsed = tray_webui_port::parse_https_port(std::string(digits.begin(), digits.end()));
  if (!parsed) return ERROR_INVALID_PARAMETER;
  auto webui_port = *parsed;
  const auto path = module_path();
  if (path.empty()) return ERROR_BAD_PATHNAME;
  const auto mutex_name = L"Local\\FoundationSunshineCoreTray-" + std::to_wstring(sunshinesvc::path_hash(path));
  const auto mutex = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
  if (mutex == nullptr) return 1;
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(mutex);
    return static_cast<int>(deliberate_exit_code);
  }

  WNDCLASSW window_class {};
  window_class.lpfnWndProc = window_proc;
  window_class.hInstance = instance;
  window_class.lpszClassName = window_class_name;
  if (RegisterClassW(&window_class) == 0) {
    CloseHandle(mutex);
    return 1;
  }

  const auto window = CreateWindowExW(0, window_class_name, L"Foundation Sunshine Core Tray", WS_OVERLAPPED,
    CW_USEDEFAULT, CW_USEDEFAULT, 0, 0, nullptr, nullptr, instance, &webui_port);
  if (window == nullptr) {
    CloseHandle(mutex);
    return 1;
  }

  MSG message {};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  CloseHandle(mutex);
  return static_cast<int>(message.wParam);
}
