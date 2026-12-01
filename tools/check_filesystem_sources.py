#!/usr/bin/env python3
"""Fail when a filesystem source is not compiled by any CMake target.

Every ``.c``/``.cc``/``.cpp`` file under ``kernel/src/fs/filesystems`` must be
named by a CMake input.  A file that no target compiles is dead code that
still looks authoritative: a fix lands in it, CI stays green, and history
records the fix as done.  ``kernel/src/fs/filesystems`` is where that already
happened once, so it is checked explicitly.

The check is textual: it looks for the source's path relative to
``kernel/src/fs`` (``filesystems/<directory>/<file>``) in every CMake input.
CMake lists sources either relative to that directory or through an absolute
variable prefix, and both spellings contain the relative path.  A reference
inside a comment therefore satisfies the check, which is why the matching
target must stay narrow.
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path

SOURCE_SUFFIXES = frozenset({".c", ".cc", ".cpp"})
ANCHOR = Path("kernel/src/fs")
FILESYSTEMS = ANCHOR / "filesystems"
SKIPPED_DIRECTORIES = frozenset({"third_party", "node_modules", "toolchain"})


def repository_root() -> Path:
    return Path(__file__).resolve().parents[1]


def skipped(directory: str) -> bool:
    return (
        directory.startswith(".")
        or directory.startswith("build")
        or directory in SKIPPED_DIRECTORIES
    )


def cmake_inputs(root: Path):
    for directory, subdirectories, files in os.walk(root):
        subdirectories[:] = sorted(name for name in subdirectories if not skipped(name))
        for name in sorted(files):
            if name == "CMakeLists.txt" or name.endswith(".cmake"):
                yield Path(directory, name)


def cmake_text(root: Path) -> str:
    chunks = []

    for path in cmake_inputs(root):
        try:
            chunks.append(path.read_text(encoding="utf-8", errors="replace"))
        except OSError as error:
            chunks.append(str(error))

    return "\n".join(chunks).replace("\\", "/")


def source_spelling(source: Path, root: Path) -> str:
    return source.relative_to(root / ANCHOR).as_posix()


def uncompiled_sources(root: Path) -> list[Path]:
    text = cmake_text(root)
    sources_directory = root / FILESYSTEMS
    missing = []

    for source in sorted(sources_directory.rglob("*")):
        if not source.is_file() or source.suffix not in SOURCE_SUFFIXES:
            continue

        if source_spelling(source, root) not in text:
            missing.append(source)

    return missing


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=repository_root(),
                        help="repository root (defaults to the checkout of this script)")
    arguments = parser.parse_args(argv)

    root = arguments.root.resolve()
    missing = uncompiled_sources(root)

    if not missing:
        return 0

    for source in missing:
        print(f"{source.relative_to(root).as_posix()} is not compiled by any CMake target")
        print("    add it to a target, or delete it if it is a dead duplicate")

    return 1


if __name__ == "__main__":
    raise SystemExit(main())
