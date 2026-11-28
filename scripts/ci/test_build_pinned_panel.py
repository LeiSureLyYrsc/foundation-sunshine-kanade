"""Focused static contract for the reusable pinned-Panel build job."""

import pathlib
import unittest

import yaml


ROOT = pathlib.Path(__file__).resolve().parents[2]
WORKFLOW_PATH = ROOT / ".github" / "workflows" / "build-pinned-panel.yml"
SCRIPT_PATH = ROOT / "scripts" / "ci" / "build-pinned-panel.ps1"


class PinnedPanelWorkflowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.workflow = yaml.safe_load(WORKFLOW_PATH.read_text(encoding="utf-8"))
        cls.script = SCRIPT_PATH.read_text(encoding="utf-8")
        cls.jobs = cls.workflow["jobs"]
        cls.job = cls.jobs["build-pinned-panel"]
        cls.steps = cls.job["steps"]
        cls.by_name = {step.get("name"): step for step in cls.steps}

    def test_reusable_workflow_has_one_read_only_windows_job_and_required_version(self):
        # PyYAML 1.1 treats the unquoted YAML key `on` as boolean True.
        trigger = self.workflow[True]["workflow_call"]["inputs"]["version"]
        self.assertEqual(trigger, {"description": "ASCII release version to inject into the Panel GUI and Stylus plugin",
                                   "required": True, "type": "string"})
        self.assertEqual(self.workflow["permissions"], {"contents": "read"})
        self.assertEqual(set(self.jobs), {"build-pinned-panel"})
        self.assertEqual(self.job["runs-on"], "windows-latest")
        self.assertEqual(self.job["permissions"], {"contents": "read"})
        names = [step.get("name") for step in self.steps]
        self.assertLess(names.index("Keep LF line endings"), names.index("Checkout the calling Core commit"))
        self.assertEqual(self.by_name["Keep LF line endings"]["run"], "git config --global core.autocrlf false")

    def test_the_core_gitlink_and_exact_committed_url_select_the_checkout(self):
        resolve = self.by_name["Resolve the committed Panel URL and gitlink"]
        checkout = self.by_name["Checkout the committed Panel gitlink"]
        verify = self.by_name["Verify the Panel checkout HEAD"]
        self.assertIn("-Mode ResolvePin", resolve["run"])
        self.assertEqual(checkout["with"]["repository"], "LeiSureLyYrsc/foundation-panel-kanade")
        self.assertEqual(checkout["with"]["ref"], "${{ steps.panel-pin.outputs.commit }}")
        self.assertEqual(checkout["with"]["path"], ".panel-source")
        self.assertFalse(checkout["with"]["persist-credentials"])
        self.assertIn("-Mode VerifyCheckout", verify["run"])
        self.assertIn("gitlink", self.script)
        self.assertIn("--blob', 'HEAD:.gitmodules'", self.script)
        self.assertIn("https://github.com/LeiSureLyYrsc/foundation-panel-kanade.git", self.script)
        self.assertIn("rev-parse', 'HEAD'", self.script)
        self.assertIn("Checked-out Panel HEAD", self.script)

    def test_pinned_toolchain_settings_native_plugin_and_locked_release_build_are_wired(self):
        mise = self.by_name["Select locked tools"]
        self.assertEqual(mise["uses"], "jdx/mise-action@5228313ee0372e111a38da051671ca30fc5a96db")
        self.assertEqual(mise["with"]["version"], "2026.11.9")
        self.assertEqual(mise["with"]["working_directory"], ".panel-source")
        self.assertIn("just setup", self.by_name["Install pinned Panel dependencies"]["run"])
        self.assertIn("node scripts/dev-env.mjs settings-env", self.by_name["Pin settings data for the renderer build"]["run"])
        self.assertEqual(self.by_name["Build the renderer with pinned settings data"]["env"]["PANEL_REQUIRE_SETTINGS_DATA"], "1")
        self.assertIn("build-native-plugins.ps1 -Configuration Release -Target x86_64-pc-windows-msvc",
                      self.by_name["Build the native Stylus plugin (release)"]["run"])
        self.assertIn("cargo build --locked --manifest-path src-tauri/Cargo.toml --release --target x86_64-pc-windows-msvc",
                      self.by_name["Build the GUI (release, locked dependencies)"]["run"])
        self.assertIn("cargo update --workspace --manifest-path src-tauri/Cargo.toml", self.script)
        self.assertIn("cargo update --workspace --manifest-path native-plugins/Cargo.toml", self.script)
        self.assertIn("--locked", self.by_name["Build the GUI (release, locked dependencies)"]["run"])

    def test_version_is_injected_and_exe_versions_and_artifact_provenance_are_verified(self):
        validate = self.by_name["Validate the injected ASCII version"]
        self.assertEqual(validate["env"]["PANEL_BUILD_VERSION"], "${{ inputs.version }}")
        self.assertIn("-Mode ValidateVersion", validate["run"])
        injection = self.by_name["Inject the run version without changing dependencies"]
        self.assertEqual(injection["env"]["PANEL_BUILD_VERSION"], "${{ inputs.version }}")
        self.assertIn("0.0.0-dev", self.script)
        for manifest in ("package.json", "src-tauri/tauri.conf.json", "src-tauri/Cargo.toml",
                         "native-plugins/stylus/Cargo.toml"):
            self.assertIn(manifest, self.script)
        for field in ("FileVersion", "ProductVersion"):
            self.assertIn(field, self.script)
        for field in ("repository", "commit", "version", "run_id", "run_attempt", "files"):
            self.assertIn(f"{field} =", self.script)
        self.assertIn("ToLowerInvariant()", self.script)
        package = self.by_name["Upload pinned Panel inputs"]
        self.assertEqual(package["with"]["name"], "pinned-panel-input")
        self.assertEqual(package["with"]["path"], "pinned-panel-input")
        self.assertEqual(package["with"]["if-no-files-found"], "error")
        self.assertEqual(sum(step.get("uses", "").startswith("actions/upload-artifact@") for step in self.steps), 1)
        self.assertIn("Join-Path $CoreRoot 'pinned-panel-input'", self.script)
        self.assertIn("repository = 'LeiSureLyYrsc/foundation-panel-kanade'", self.script)
        self.assertIn("Join-Path $PanelRoot 'src-tauri/Cargo.toml'", self.script)
        self.assertIn("Join-Path $PanelRoot 'native-plugins/stylus/Cargo.toml'", self.script)

    def test_job_does_not_install_package_or_publish_release_outputs(self):
        text = WORKFLOW_PATH.read_text(encoding="utf-8").lower()
        for forbidden in ("nsis", "build-gui-component-installer", "gh release", "deploy", "create-release"):
            self.assertNotIn(forbidden, text)
        self.assertNotIn("actions/deploy", text)


if __name__ == "__main__":
    unittest.main()
