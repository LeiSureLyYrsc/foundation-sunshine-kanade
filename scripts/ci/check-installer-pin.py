#!/usr/bin/env python3
"""Fail when the Panel release pin is not the committed Panel gitlink.

usage: check-installer-pin.py [--root DIR] [--pin FILE] [--gitlink PATH]

This is an offline diagnostic for the optional, legacy release-asset input. It checks the
manifest's shape and its agreement with the gitlink. The release downloader additionally
checks the committed repository URL and the asset digest before use. Passing this diagnostic
alone does not authenticate a release. The default workflow builds from source and does not
need a release-asset pin; a deliberately absent or old pin is not a source-build failure.
"""

import argparse
import json
import pathlib
import re
import subprocess
import sys

PIN = pathlib.Path("scripts") / "installer-inputs.json"
GITLINK = "src_assets/common/sunshine-control-panel"
COMMIT = re.compile(r"^[0-9a-f]{40}$")
SHA256 = re.compile(r"^[0-9a-f]{64}$")
TREE_ENTRY = re.compile(r"^160000 commit ([0-9a-f]{40})\t")
FIELDS = ("repository", "tag", "commit", "asset", "sha256")


class PinError(ValueError):
    pass


def read_pin(path: pathlib.Path) -> dict:
    """The `gui` entry of the pin file, with every field present and both hashes complete."""
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except OSError as error:
        raise PinError(f"cannot read {path}: {error}") from error
    except json.JSONDecodeError as error:
        raise PinError(f"{path} is not valid JSON: {error}") from error
    gui = data.get("gui") if isinstance(data, dict) else None
    if not isinstance(gui, dict):
        raise PinError(f"{path} has no gui entry")
    for field in FIELDS:
        value = gui.get(field)
        if not isinstance(value, str) or not value:
            raise PinError(f"{path}: gui.{field} is missing or empty")
    if not COMMIT.match(gui["commit"]):
        raise PinError(f"{path}: gui.commit {gui['commit']!r} is not a 40-character lowercase commit")
    if not SHA256.match(gui["sha256"]):
        raise PinError(f"{path}: gui.sha256 {gui['sha256']!r} is not a 64-character lowercase sha256")
    return gui


def committed_gitlink(root: pathlib.Path, path: str = GITLINK) -> str:
    """The commit HEAD records at the submodule path (a gitlink, mode 160000)."""
    result = subprocess.run(["git", "-C", str(root), "ls-tree", "HEAD", "--", path],
                            capture_output=True, text=True)
    if result.returncode != 0:
        raise PinError(f"cannot read the committed gitlink of {path}: {result.stderr.strip()[:200]}")
    match = TREE_ENTRY.match(result.stdout.strip())
    if not match:
        raise PinError(f"HEAD records no submodule gitlink at {path}")
    return match.group(1)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[2])
    parser.add_argument("--pin", type=pathlib.Path, help="default: <root>/scripts/installer-inputs.json")
    parser.add_argument("--gitlink", default=GITLINK)
    args = parser.parse_args(argv)
    try:
        gui = read_pin(args.pin or args.root / PIN)
        gitlink = committed_gitlink(args.root, args.gitlink)
    except PinError as error:
        print(f"::error title=Installer pin::{error}")
        return 1
    print(f"Panel gitlink: {gitlink}")
    print(f"pin: {gui['repository']} {gui['tag']} ({gui['commit']}) {gui['asset']} sha256 {gui['sha256']}")
    if gitlink != gui["commit"]:
        print(f"::error title=Installer pin::the committed Panel submodule is at {gitlink} but scripts/installer-inputs.json "
              f"pins the GUI of {gui['commit']} ({gui['tag']}); bump the pin together with the submodule")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
