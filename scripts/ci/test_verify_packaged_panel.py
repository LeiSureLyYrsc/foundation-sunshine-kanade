"""Focused tests for the Panel input and portable-package byte verifier."""

import hashlib
import importlib.util
import json
import pathlib
import subprocess
import tempfile
import unittest
import zipfile


ROOT = pathlib.Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("verify_packaged_panel", pathlib.Path(__file__).with_name("verify-packaged-panel.py"))
VERIFY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFY)


def write_source(directory, *, run_id=123, run_attempt=2, files=None, **overrides):
    directory.mkdir(parents=True, exist_ok=True)
    blobs = files or {
        "sunshine-gui.exe": b"gui",
        "alkaidlab-plugin-stylus.dll": b"stylus",
    }
    hashes = {}
    for name, data in blobs.items():
        (directory / name).write_bytes(data)
        hashes[name] = hashlib.sha256(data).hexdigest()
    manifest = {
        "repository": VERIFY.REPOSITORY,
        "commit": VERIFY.committed_panel_commit(ROOT),
        "version": "2026.1129.1",
        "run_id": run_id,
        "run_attempt": run_attempt,
        "files": hashes,
    }
    manifest.update(overrides)
    (directory / "panel-source.json").write_text(json.dumps(manifest), encoding="utf-8")
    return manifest


def write_archive(path, files):
    with zipfile.ZipFile(path, "w") as archive:
        for name, data in files.items():
            archive.writestr(f"Sunshine/assets/gui/{name}", data)


class SourceManifestTest(unittest.TestCase):
    def test_source_manifest_requires_exact_metadata_types_and_hashes(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = pathlib.Path(tmp)
            write_source(directory)
            result = VERIFY.verify_source(directory, ROOT, "2026.1129.1", 123, 2)
            self.assertEqual(result["run_id"], 123)
            self.assertEqual(set(result["files"]), VERIFY.REQUIRED_FILES)

            manifest = json.loads((directory / "panel-source.json").read_text())
            manifest["run_id"] = "123"
            (directory / "panel-source.json").write_text(json.dumps(manifest), encoding="utf-8")
            with self.assertRaises(VERIFY.VerificationError):
                VERIFY.verify_source(directory, ROOT, "2026.1129.1", 123, 2)

    def test_source_file_mutation_is_rejected_even_when_manifest_is_unchanged(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = pathlib.Path(tmp)
            write_source(directory)
            (directory / "sunshine-gui.exe").write_bytes(b"rewritten")
            with self.assertRaisesRegex(VERIFY.VerificationError, "SHA-256 mismatch"):
                VERIFY.verify_source(directory, ROOT, "2026.1129.1", 123, 2)


class PortableArchiveTest(unittest.TestCase):
    def test_portable_archive_must_match_both_required_panel_files_byte_for_byte(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            source = root / "source"
            files = {
                "sunshine-gui.exe": b"gui",
                "alkaidlab-plugin-stylus.dll": b"stylus",
                "WebView2Loader.dll": b"loader",
            }
            write_source(source, files=files)
            archive = root / "portable.zip"
            write_archive(archive, files)
            self.assertEqual(VERIFY.verify_archive(source, archive), {name: hashlib.sha256(data).hexdigest() for name, data in files.items()})

            write_archive(archive, {**files, "sunshine-gui.exe": b"rewritten"})
            with self.assertRaisesRegex(VERIFY.VerificationError, "rewrote sunshine-gui.exe"):
                VERIFY.verify_archive(source, archive)

    def test_paired_directory_uses_its_provenance_and_is_supported_by_archive_mode(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            source = root / "paired"
            source.mkdir()
            files = {"sunshine-gui.exe": b"gui", "alkaidlab-plugin-stylus.dll": b"stylus"}
            for name, data in files.items():
                (source / name).write_bytes(data)
            (source / "paired-build.json").write_text(json.dumps({
                "repository": VERIFY.REPOSITORY,
                "commit": VERIFY.committed_panel_commit(ROOT),
                "run_id": "456",
            }), encoding="utf-8")
            archive = root / "portable.zip"
            write_archive(archive, files)
            self.assertEqual(set(VERIFY.verify_archive(source, archive, "456")), set(files))
            with self.assertRaises(VERIFY.VerificationError):
                VERIFY.verify_archive(source, archive, "457")


class WorkflowWiringTest(unittest.TestCase):
    def test_package_step_checks_license_path_and_archive_verifier(self):
        workflow = (ROOT / ".github/workflows/main.yml").read_text(encoding="utf-8")
        self.assertIn("Sunshine/licenses/foundation-panel/LICENSE; do", workflow)
        self.assertIn("verify-packaged-panel.py --directory \"$(cygpath -u \"$GUI_BUNDLE_DIR\")\"", workflow)
        self.assertIn("--archive ./cpack_artifacts/Sunshine.zip", workflow)
        self.assertIn("sparse-checkout: scripts/ci", workflow)
        changes_checkout = workflow.split("  changes:\n", 1)[1].split("  docs-check:\n", 1)[0]
        self.assertNotIn("scripts/ci/panel-version.txt", changes_checkout.split("# An explicitly paired", 1)[0])


if __name__ == "__main__":
    unittest.main()
