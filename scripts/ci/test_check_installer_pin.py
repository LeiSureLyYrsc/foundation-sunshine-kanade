"""check-installer-pin.py: the Panel release pin must be the committed Panel gitlink.

The optional release downloader also verifies the repository URL and bytes before use.
The default source-build workflow is independent of this diagnostic.
"""

import contextlib
import importlib.util
import io
import json
import pathlib
import subprocess
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("check_installer_pin", HERE / "check-installer-pin.py")
CHECK = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CHECK)

GITLINK = CHECK.GITLINK
COMMIT = "3567a0a1cd355111ba533b66920165e40b7cdc2f"
OTHER = "aba32f1a0a8940839a6d884a236019393f2ccf76"
SHA256 = "09abacced8ecd294f019225ac2c5a12d19965bd3ae7ab9970c89f7db98838145"


def gui(**overrides):
    entry = {
        "repository": "AlkaidLab/foundation-panel",
        "tag": "v2026.1126.70523",
        "commit": COMMIT,
        "asset": "sunshine-gui-windows-x64.zip",
        "sha256": SHA256,
    }
    entry.update(overrides)
    return entry


class Repository:
    """A throwaway git repository with one commit that records a submodule gitlink."""

    def __init__(self, test, gitlink=COMMIT):
        self.root = pathlib.Path(test.enterContext(tempfile.TemporaryDirectory()))
        self.git("init", "-q")
        self.git("config", "user.email", "ci@example.invalid")
        self.git("config", "user.name", "CI")
        self.git("config", "commit.gpgsign", "false")
        (self.root / GITLINK).mkdir(parents=True)
        self.git("update-index", "--add", "--cacheinfo", f"160000,{gitlink},{GITLINK}")
        (self.root / "README").write_text("tree\n", encoding="utf-8")
        self.git("add", "README")
        self.git("commit", "-q", "-m", "one commit")
        (self.root / "scripts").mkdir()
        self.pin = self.root / CHECK.PIN

    def git(self, *args):
        result = subprocess.run(["git", "-C", str(self.root), *args], capture_output=True, text=True)
        if result.returncode != 0:
            raise AssertionError(f"git {args} failed: {result.stderr}")
        return result.stdout

    def write_pin(self, entry=None):
        body = {"gui": gui() if entry is None else entry}
        self.pin.write_text(json.dumps(body, indent=2) + "\n", encoding="utf-8")

    def run(self, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = CHECK.main(["--root", str(self.root), *args])
        return code, out.getvalue()


class MatchTest(unittest.TestCase):
    def test_a_pin_of_the_committed_gitlink_passes(self):
        repo = Repository(self)
        repo.write_pin()
        code, out = repo.run()
        self.assertEqual(code, 0, out)
        self.assertIn(COMMIT, out)

    def test_the_read_me_that_ships_a_repository_but_not_its_commit_value_is_not_compared(self):
        # This diagnostic validates the gitlink, not the repository URL. The actual downloader checks both.
        repo = Repository(self)
        repo.write_pin(gui(repository="SomeoneElse/foundation-panel"))
        code, out = repo.run()
        self.assertEqual(code, 0, out)


class MismatchTest(unittest.TestCase):
    def test_a_pin_that_was_not_bumped_with_the_submodule_fails(self):
        repo = Repository(self)
        repo.write_pin(gui(commit=OTHER))
        code, out = repo.run()
        self.assertEqual(code, 1)
        self.assertIn("::error title=Installer pin::", out)
        self.assertIn(OTHER, out)
        self.assertIn(COMMIT, out)
        self.assertIn("bump the pin together with the submodule", out)


class PinShapeTest(unittest.TestCase):
    def assertRejected(self, entry, message):
        repo = Repository(self)
        repo.write_pin(entry)
        code, out = repo.run()
        self.assertEqual(code, 1, out)
        self.assertIn(message, out)

    def test_a_short_commit_is_rejected_rather_than_prefix_matched(self):
        self.assertRejected(gui(commit=COMMIT[:12]), "40-character lowercase commit")

    def test_an_uppercase_commit_is_rejected(self):
        self.assertRejected(gui(commit=COMMIT.upper()), "40-character lowercase commit")

    def test_a_truncated_sha256_is_rejected(self):
        self.assertRejected(gui(sha256=SHA256[:63]), "64-character lowercase sha256")

    def test_an_uppercase_sha256_is_rejected(self):
        self.assertRejected(gui(sha256=SHA256.upper()), "64-character lowercase sha256")

    def test_a_missing_field_is_rejected(self):
        for field in CHECK.FIELDS:
            entry = gui()
            del entry[field]
            self.assertRejected(entry, f"gui.{field} is missing or empty")

    def test_an_empty_field_is_rejected(self):
        self.assertRejected(gui(tag=""), "gui.tag is missing or empty")

    def test_a_pin_without_a_gui_entry_is_rejected(self):
        repo = Repository(self)
        repo.pin.write_text('{"setupUi": {"commit": "x"}}\n', encoding="utf-8")
        code, out = repo.run()
        self.assertEqual(code, 1)
        self.assertIn("has no gui entry", out)

    def test_malformed_json_is_an_error_not_a_pass(self):
        repo = Repository(self)
        repo.pin.write_text('{"gui": \n', encoding="utf-8")
        code, out = repo.run()
        self.assertEqual(code, 1)
        self.assertIn("not valid JSON", out)

    def test_a_missing_pin_file_is_an_error_not_a_pass(self):
        repo = Repository(self)
        code, out = repo.run()
        self.assertEqual(code, 1)
        self.assertIn("cannot read", out)


class GitlinkTest(unittest.TestCase):
    def test_a_submodule_path_that_is_not_a_gitlink_is_an_error(self):
        repo = Repository(self)
        repo.write_pin()
        (repo.root / GITLINK).rmdir()
        repo.git("rm", "-q", "--cached", GITLINK)
        (repo.root / GITLINK).write_text("plain file\n", encoding="utf-8")
        repo.git("add", GITLINK)
        repo.git("commit", "-q", "-m", "a plain file where the submodule was")
        code, out = repo.run()
        self.assertEqual(code, 1)
        self.assertIn("no submodule gitlink", out)

    def test_an_unknown_path_is_read_from_the_given_tree_path(self):
        repo = Repository(self)
        repo.write_pin()
        code, out = repo.run("--gitlink", "src_assets/common/sunshine-control-panel")
        self.assertEqual(code, 0, out)

    def test_the_default_root_is_the_repository_of_the_script(self):
        # scripts/ci/check-installer-pin.py sits two directories below the superproject it checks
        self.assertEqual(CHECK.PIN, pathlib.Path("scripts") / "installer-inputs.json")
        self.assertEqual(pathlib.Path(__file__).resolve().parents[2] / CHECK.PIN, HERE.parent / "installer-inputs.json")


if __name__ == "__main__":
    unittest.main()
