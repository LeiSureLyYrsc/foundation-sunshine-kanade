"""Source contracts for the user-session tray; no SCM or Explorer interaction."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
TRAY = (ROOT / 'tools/sunshine_tray.cpp').read_text(encoding='utf-8')


class NativeCoreTray(unittest.TestCase):
    def test_brand_resource_is_built_and_loaded_from_this_executable(self):
        self.assertIn('sunshine_tray.rc', (ROOT / 'tools/CMakeLists.txt').read_text(encoding='utf-8'))
        self.assertIn('1 ICON "@SUNSHINE_ICON_PATH@"', (ROOT / 'tools/sunshine_tray.rc.in').read_text())
        self.assertIn('GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1)', TRAY)
        self.assertNotIn('IDI_APPLICATION', TRAY)

    def test_shell_restart_and_late_notification_area(self):
        self.assertIn('RegisterWindowMessageW(L"TaskbarCreated")', TRAY)
        self.assertIn('message == taskbar_created) { register_icon(window)', TRAY)
        self.assertIn('SetTimer(window, icon_retry_timer', TRAY)
        self.assertIn('wparam == icon_retry_timer) register_icon(window)', TRAY)
        self.assertNotIn('HWND_MESSAGE', TRAY)  # would not receive broadcasts

    def test_service_mode_and_portable_mode_are_distinct(self):
        svc = (ROOT / 'tools/sunshinesvc.cpp').read_text(encoding='utf-8')
        core = (ROOT / 'src/platform/windows/misc.cpp').read_text(encoding='utf-8')
        self.assertIn('L" --service --webui-port="', svc)
        self.assertNotIn('--service --webui-port=', core)
        self.assertIn('service_mode ? 0 : MF_GRAYED', TRAY)
        self.assertIn('if (!service_mode) return ERROR_SERVICE_DOES_NOT_EXIST', TRAY)

    def test_stop_is_confirmed_checked_and_separate_from_quit(self):
        stop = TRAY.split('DWORD request_stop()', 1)[1].split('std::wstring\n  webui_url', 1)[0]
        self.assertIn('L"SunshineService", SERVICE_QUERY_CONFIG | SERVICE_STOP', stop)
        self.assertLess(stop.index('CompareStringOrdinal'), stop.index('ControlService('))
        action = TRAY.split('case stop_service_command:', 1)[1]
        self.assertLess(action.index('MB_DEFBUTTON2'), action.index('request_stop()'))
        self.assertNotIn('request_stop', TRAY.split('case exit_tray_command:', 1)[1].split('case stop_service_command:', 1)[0])
        for forbidden in ('SERVICE_ALL_ACCESS', 'SC_MANAGER_ALL_ACCESS', 'TerminateProcess'):
            self.assertNotIn(forbidden, TRAY)

    def test_elevation_only_opens_the_fixed_windows_services_console_after_consent(self):
        self.assertEqual(TRAY.count('L"runas"'), 1)
        self.assertIn('else if (error == ERROR_ACCESS_DENIED) offer_services_console(window, zh)', TRAY)
        console = TRAY.split('void offer_services_console', 1)[1].split('show_menu(', 1)[0]
        self.assertLess(console.index('!= IDYES) return'), console.index('ShellExecuteExW('))
        for text in ('GetSystemDirectoryW', 'mmc.exe', 'services.msc', 'launch.lpDirectory = directory', 'launch.hwnd = owner'):
            self.assertIn(text, console)
        self.assertNotIn('ControlService(', console)

    def test_compiled_resource_smoke_does_not_start_a_tray_or_stop_a_service(self):
        smoke = TRAY.split('== L"--check-icon") {', 1)[1].split('}', 1)[0]
        self.assertIn('RT_GROUP_ICON', smoke)
        self.assertIn('LoadIconW(instance', smoke)
        self.assertNotIn('request_stop', smoke)
        self.assertIn("-ArgumentList '--check-icon'", (ROOT / '.github/workflows/main.yml').read_text(encoding='utf-8'))
