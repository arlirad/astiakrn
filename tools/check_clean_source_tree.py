#!/usr/bin/env python3
"""Fail when a test run leaves the source tree dirty.

A test that writes its output into the source tree instead of
``CMAKE_CURRENT_BINARY_DIR`` makes ``git status`` useless for spotting real
changes and tempts developers to commit generated artifacts.  This guard runs
``git status --porcelain`` and reports every path that is not clean.

``--self-test`` is the negative control: it builds a throwaway repository,
proves an empty tree passes, then creates a temporary file and proves the
guard fires.
"""

from __future__ import annotations

import argparse
import pathlib
import subprocess
import sys
import tempfile


def git_status(root: pathlib.Path) -> tuple[int, str]:
    result = subprocess.run(
        [
            "git",
            "-C",
            str(root),
            "status",
            "--porcelain",
            "--untracked-files=all",
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode != 0:
        raise RuntimeError(result.stderr.strip() or "git status failed")
    return result.returncode, result.stdout


def dirty_entries(root: pathlib.Path) -> list[str]:
    _, output = git_status(root)
    return [line for line in output.splitlines() if line]


def run(root: pathlib.Path) -> int:
    entries = dirty_entries(root)
    if not entries:
        return 0
    print(
        f"{root} is not clean after the test suite; generated files must go "
        "under CMAKE_CURRENT_BINARY_DIR:",
        file=sys.stderr,
    )
    for entry in entries:
        print(f"  {entry}", file=sys.stderr)
    return 1


def invoke(root: pathlib.Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, __file__, "--root", str(root)],
        capture_output=True,
        text=True,
        check=False,
    )


def self_test() -> int:
    with tempfile.TemporaryDirectory() as temporary:
        root = pathlib.Path(temporary)
        subprocess.run(
            ["git", "init", "--quiet", str(root)],
            check=True,
            capture_output=True,
            text=True,
        )
        clean = invoke(root)
        if clean.returncode != 0:
            print("self-test: empty repository was reported dirty", file=sys.stderr)
            return 1
        artifact = root / "build-guard-self-test"
        artifact.write_text("temporary artifact\n")
        dirty = invoke(root)
        if dirty.returncode != 1 or artifact.name not in dirty.stderr:
            print("self-test: guard did not fire on a new file", file=sys.stderr)
            return 1
        artifact.unlink()
        cleared = invoke(root)
        if cleared.returncode != 0:
            print("self-test: guard did not clear after cleanup", file=sys.stderr)
            return 1
    print("self-test: guard fires on a new file and clears after cleanup")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--root",
        type=pathlib.Path,
        default=pathlib.Path(__file__).resolve().parents[1],
        help="repository to inspect (default: this script's repository)",
    )
    parser.add_argument(
        "--self-test",
        action="store_true",
        help="prove the guard fires on a temporary file",
    )
    arguments = parser.parse_args()

    if arguments.self_test:
        return self_test()
    try:
        return run(arguments.root.resolve())
    except RuntimeError as error:
        print(f"check_clean_source_tree: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
