#!/usr/bin/env python3
"""Verify the same-run Panel input and its byte-for-byte copy in a portable archive.

usage: verify-packaged-panel.py --directory DIR --version VERSION --run-id ID --run-attempt ATTEMPT
       verify-packaged-panel.py --directory DIR --archive PORTABLE.zip

The artifact name is not provenance. The manifest, committed gitlink, current run identity and SHA-256 of every
permitted bundle file are checked before configure. The archive mode checks that CPack did not rewrite any Panel
executable, plugin or optional WebView2 loader while packaging.
"""

import argparse
import hashlib
import json
import pathlib
import re
import subprocess
import sys
import zipfile


REPOSITORY = "LeiSureLyYrsc/foundation-panel-kanade"
PANEL_PATH = "src_assets/common/sunshine-control-panel"
REQUIRED_FILES = {"sunshine-gui.exe", "alkaidlab-plugin-stylus.dll"}
OPTIONAL_FILES = {"WebView2Loader.dll"}
SHA256 = re.compile(r"^[0-9a-f]{64}$")
COMMIT = re.compile(r"^[0-9a-f]{40}$")
SEMVER = re.compile(r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z.-]+)?$")


class VerificationError(ValueError):
    pass


def committed_panel_commit(root: pathlib.Path) -> str:
    result = subprocess.run(
        ["git", "-C", str(root), "rev-parse", f"HEAD:{PANEL_PATH}"],
        capture_output=True,
        text=True,
        check=False,
    )
    commit = result.stdout.strip()
    if result.returncode or not COMMIT.fullmatch(commit):
        raise VerificationError(f"cannot resolve the committed Panel gitlink: {result.stderr.strip()}")
    return commit


def _read_json(directory: pathlib.Path, filename: str) -> dict:
    manifest_path = directory / filename
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise VerificationError(f"cannot read {filename}: {error}") from error
    if not isinstance(manifest, dict):
        raise VerificationError(f"{filename} must be a JSON object")
    return manifest


def _actual_hashes(directory: pathlib.Path, manifest: dict) -> dict[str, str]:
    declared = manifest.get("files")
    if not isinstance(declared, dict):
        raise VerificationError("panel-source.json files must be a filename-to-SHA-256 object")
    names = set(declared)
    if not REQUIRED_FILES <= names or names - REQUIRED_FILES - OPTIONAL_FILES:
        raise VerificationError("Panel files must include the GUI and Stylus DLL, with only optional WebView2Loader.dll")

    try:
        entries = list(directory.iterdir())
    except OSError as error:
        raise VerificationError(f"cannot list Panel artifact directory: {error}") from error
    manifest_name = "panel-source.json" if (directory / "panel-source.json").is_file() else "paired-build.json"
    if any(entry.is_symlink() or not entry.is_file() for entry in entries) or {entry.name for entry in entries} != names | {manifest_name}:
        raise VerificationError(f"Panel artifact directory must contain exactly {manifest_name} and its declared files")

    actual = {}
    for name, expected in declared.items():
        if not isinstance(name, str) or not isinstance(expected, str) or not SHA256.fullmatch(expected):
            raise VerificationError(f"invalid lowercase SHA-256 entry for {name!r}")
        try:
            digest = hashlib.sha256((directory / name).read_bytes()).hexdigest()
        except OSError as error:
            raise VerificationError(f"cannot read Panel artifact file {name}: {error}") from error
        if digest != expected:
            raise VerificationError(f"SHA-256 mismatch for {name}: manifest {expected}, actual {digest}")
        actual[name] = digest
    return actual


def verify_source(directory: pathlib.Path, root: pathlib.Path, version: str, run_id: int, run_attempt: int) -> dict:
    manifest = _read_json(directory, "panel-source.json")
    expected_keys = {"repository", "commit", "version", "run_id", "run_attempt", "files"}
    if set(manifest) != expected_keys:
        raise VerificationError(f"panel-source.json must contain exactly {sorted(expected_keys)}")
    if manifest.get("repository") != REPOSITORY:
        raise VerificationError(f"unexpected Panel repository: {manifest.get('repository')!r}")
    commit = manifest.get("commit")
    if not isinstance(commit, str) or not COMMIT.fullmatch(commit):
        raise VerificationError("Panel commit must be a full lowercase 40-character commit string")
    expected_commit = committed_panel_commit(root)
    if commit != expected_commit:
        raise VerificationError(f"Panel manifest commit {commit} does not match committed gitlink {expected_commit}")
    manifest_version = manifest.get("version")
    if not isinstance(manifest_version, str) or not SEMVER.fullmatch(manifest_version) or manifest_version == "0.0.0-dev":
        raise VerificationError("Panel version must be an allowed SemVer string, not 0.0.0-dev")
    if manifest_version != version:
        raise VerificationError(f"Panel manifest version {manifest_version} does not match expected {version}")
    for key, expected in (("run_id", run_id), ("run_attempt", run_attempt)):
        value = manifest.get(key)
        if isinstance(value, bool) or not isinstance(value, int) or value != expected:
            raise VerificationError(f"Panel {key} must be integer {expected}, got {value!r}")
    hashes = _actual_hashes(directory, manifest)
    return {"repository": REPOSITORY, "commit": commit, "version": manifest_version,
            "run_id": run_id, "run_attempt": run_attempt, "files": hashes}


def verify_archive(directory: pathlib.Path, archive: pathlib.Path, gui_run_id: str = "") -> dict[str, str]:
    if (directory / "panel-source.json").is_file():
        manifest = _read_json(directory, "panel-source.json")
        hashes = _actual_hashes(directory, manifest)
    else:
        manifest = _read_json(directory, "paired-build.json")
        if manifest.get("repository") != REPOSITORY or not isinstance(manifest.get("commit"), str) or not COMMIT.fullmatch(manifest["commit"]):
            raise VerificationError("paired-build.json has an unexpected repository or invalid commit")
        if gui_run_id and str(manifest.get("run_id")) != gui_run_id:
            raise VerificationError("paired-build.json run_id does not match the selected gui_run_id")
        names = {entry.name for entry in directory.iterdir() if entry.is_file() and not entry.is_symlink()}
        bundle_names = names - {"paired-build.json"}
        if not REQUIRED_FILES <= bundle_names or bundle_names - REQUIRED_FILES - OPTIONAL_FILES:
            raise VerificationError("paired GUI directory must contain the GUI and Stylus DLL, with only optional WebView2Loader.dll")
        hashes = {}
        for name in bundle_names:
            hashes[name] = hashlib.sha256((directory / name).read_bytes()).hexdigest()
    if not REQUIRED_FILES <= set(hashes):
        raise VerificationError("verified Panel inputs do not contain the required GUI and Stylus DLL")
    try:
        with zipfile.ZipFile(archive) as package:
            names = package.namelist()
            if len(names) != len(set(names)):
                raise VerificationError("portable archive contains duplicate entries")
            by_basename = {
                name[len("Sunshine/assets/gui/"):]: name
                for name in names
                if name.startswith("Sunshine/assets/gui/") and name[len("Sunshine/assets/gui/"):]
            }
            for name, expected in hashes.items():
                archive_name = f"Sunshine/assets/gui/{name}"
                if archive_name not in names:
                    raise VerificationError(f"portable archive is missing {archive_name}")
                actual = hashlib.sha256(package.read(archive_name)).hexdigest()
                if actual != expected:
                    raise VerificationError(f"portable archive rewrote {name}: input {expected}, packaged {actual}")
            unexpected = (set(by_basename) & (REQUIRED_FILES | OPTIONAL_FILES)) - set(hashes)
            if unexpected:
                raise VerificationError(f"portable archive contains GUI files absent from the verified input: {sorted(unexpected)}")
    except (OSError, zipfile.BadZipFile, KeyError) as error:
        if isinstance(error, VerificationError):
            raise
        raise VerificationError(f"cannot inspect portable archive {archive}: {error}") from error
    return hashes


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", required=True, type=pathlib.Path, help="unpacked Panel bundle directory")
    parser.add_argument("--root", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[2],
                        help="Core checkout containing the committed Panel gitlink")
    parser.add_argument("--version")
    parser.add_argument("--run-id", type=int)
    parser.add_argument("--run-attempt", type=int)
    parser.add_argument("--archive", type=pathlib.Path, help="portable ZIP to byte-compare against the input")
    parser.add_argument("--gui-run-id", default="", help="selected paired GUI run id when using paired-build.json")
    args = parser.parse_args(argv)
    try:
        if args.archive:
            hashes = verify_archive(args.directory, args.archive, args.gui_run_id)
            print("Portable Panel files match input byte-for-byte: " + ", ".join(sorted(hashes)))
        else:
            if args.version is None or args.run_id is None or args.run_attempt is None:
                raise VerificationError("--version, --run-id and --run-attempt are required when verifying the Panel source")
            manifest = verify_source(args.directory, args.root, args.version, args.run_id, args.run_attempt)
            print(f"Verified Panel {manifest['commit']} version {manifest['version']} for run {args.run_id}/{args.run_attempt}")
    except VerificationError as error:
        print(f"::error title=Panel artifact::{error}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
