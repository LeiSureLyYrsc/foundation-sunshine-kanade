"""Source contracts for the user-session tray; no SCM or Explorer interaction."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
TRAY = (ROOT / 'tools/sunshine_tray.cpp').read_text(encoding='utf-8')


class NativeCoreTray(unittest.TestCase):
    def test_shared_icon_is_resolved_before_entering_tools(self):
        parent = (ROOT / 'cmake/compile_definitions/windows.cmake').read_text(encoding='utf-8')
        self.assertLess(parent.index('include("${CMAKE_CURRENT_LIST_DIR}/windows_icon.cmake")'), parent.index('add_subdirectory(tools)'))
        self.assertEqual((ROOT / 'assets/brand/sunshine.ico').read_bytes()[:4], b'\x00\x00\x01\x00')

    @unittest.skipUnless(shutil.which('cmake'), 'cmake not on PATH (runs on CI)')
    def test_rc_generated_in_tools_directory(self):
        # A language-free fixture: actual CMake directory inheritance and template
        # expansion, without configuring Sunshine dependencies or compiling a PE.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tools = root / 'tools'
            tools.mkdir()
            icon = root / 'assets/brand/sunshine.ico'
            icon.parent.mkdir(parents=True)
            shutil.copyfile(ROOT / 'assets/brand/sunshine.ico', icon)
            override = root / 'custom icon.ico'
            shutil.copyfile(icon, override)
            module = (ROOT / 'cmake/compile_definitions/windows_icon.cmake').as_posix()
            (root / 'CMakeLists.txt').write_text(f'cmake_minimum_required(VERSION 3.25)\nproject(tray_fixture NONE)\ninclude("{module}")\nadd_subdirectory(tools)\n')
            shutil.copyfile(ROOT / 'tools/sunshine_tray.rc.in', tools / 'sunshine_tray.rc.in')
            child = (ROOT / 'tools/CMakeLists.txt').read_text(encoding='utf-8')
            rule = next(line.strip() for line in child.splitlines() if line.strip().startswith('configure_file(sunshine_tray.rc.in '))
            (tools / 'CMakeLists.txt').write_text(rule + '\n')
            for name, value in [('default', None), ('override', override), ('missing', root / 'gone.ico')]:
                with self.subTest(name=name):
                    build = root / name
                    cmd = ['cmake', '-S', str(root), '-B', str(build)]
                    if value: cmd.append(f'-DSUNSHINE_ICON_PATH={value.as_posix()}')
                    result = subprocess.run(cmd, capture_output=True, text=True)
                    if name == 'missing':
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn('SUNSHINE_ICON_PATH', result.stderr)
                    else:
                        self.assertEqual(result.returncode, 0, result.stderr)
                        resource = (build / 'tools/sunshine_tray.rc').read_text().strip()
                        entry = re.fullmatch(r'1 ICON "([^"\r\n]+)"', resource)
                        self.assertIsNotNone(entry, resource)
                        # CMake can expand the Windows 8.3 alias of the temp directory.
                        self.assertTrue((value or icon).samefile(entry.group(1)), resource)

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
