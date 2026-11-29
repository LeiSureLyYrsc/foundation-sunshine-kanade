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

#include <iterator>
#include <string>
#include <string_view>

#include "src/tray/webui_port.h"
#include "sunshinesvc_state.h"

namespace {
  constexpr UINT tray_callback_message = WM_APP + 1;
  constexpr UINT open_webui_command = 1001;
  constexpr UINT about_command = 1002;
  constexpr UINT exit_tray_command = 1003;
  constexpr UINT tray_icon_id = 1;
  constexpr auto deliberate_exit_code = sunshinesvc::GUI_AGENT_DELIBERATE_QUIT_EXIT_CODE;
  constexpr wchar_t window_class_name[] = L"FoundationSunshineCoreTray";
  NOTIFYICONDATAW tray_icon {};

  std::wstring
  webui_url(std::uint16_t port) {
    return L"https://localhost:" + std::to_wstring(port);
  }

  bool
  is_chinese_ui() {
    return PRIMARYLANGID(LANGIDFROMLCID(GetUserDefaultUILanguage())) == LANG_CHINESE;
  }

  void
  show_menu(HWND window) {
    const bool chinese = is_chinese_ui();
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, open_webui_command, chinese ? L"打开 Sunshine 网页面板" : L"Open Sunshine Web UI");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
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
        tray_icon.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        StringCchCopyW(tray_icon.szTip, std::size(tray_icon.szTip), L"Foundation Sunshine Core");
        if (!Shell_NotifyIconW(NIM_ADD, &tray_icon)) return -1;
        tray_icon.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &tray_icon);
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
            DestroyWindow(window);
            return 0;
          default:
            break;
        }
        break;
      case WM_DESTROY:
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
  constexpr std::wstring_view prefix = L"--webui-port=";
  const std::wstring_view args { command_line ? command_line : L"" };
  if (!args.starts_with(prefix)) return ERROR_INVALID_PARAMETER;
  const auto digits = args.substr(prefix.size());
  if (digits.empty() || digits.size() > 5 || digits.find_first_not_of(L"0123456789") != std::wstring_view::npos) return ERROR_INVALID_PARAMETER;
  const auto parsed = tray_webui_port::parse_https_port(std::string(digits.begin(), digits.end()));
  if (!parsed) return ERROR_INVALID_PARAMETER;
  auto webui_port = *parsed;
  const auto mutex = CreateMutexW(nullptr, FALSE, L"Local\\FoundationSunshineCoreTray");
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
