#!/usr/bin/env python3
"""Tests for tools/check_filesystem_sources.py."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
REPO_ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))

import check_filesystem_sources as checker

CHECKER = TOOLS / "check_filesystem_sources.py"


class CheckFilesystemSourcesTest(unittest.TestCase):
    def setUp(self):
        self._temporary = tempfile.TemporaryDirectory()
        self.root = Path(self._temporary.name)
        self.sources = self.root / "kernel/src/fs/filesystems"
        self.sources.mkdir(parents=True)
        (self.root / "CMakeLists.txt").write_text("project(example)\n")

    def tearDown(self):
        self._temporary.cleanup()

    def add_source(self, relative: str, reference: str | None = None):
        source = self.sources / relative
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_text("int example;\n")

        if reference is not None:
            cmake = self.root / "kernel/src/fs/CMakeLists.txt"
            cmake.write_text(f"add_library(fs STATIC {reference})\n")

        return source

    def run_checker(self):
        return subprocess.run(
            [sys.executable, str(CHECKER), "--root", str(self.root)],
            capture_output=True,
            text=True,
            check=False,
        )

    def test_referenced_source_passes(self):
        self.add_source("alpha/built.cpp", "filesystems/alpha/built.cpp")

        result = self.run_checker()

        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_unreferenced_source_fails_and_is_named(self):
        self.add_source("alpha/built.cpp", "filesystems/alpha/built.cpp")
        self.add_source("alpha/orphan.cpp")

        result = self.run_checker()

        self.assertEqual(result.returncode, 1)
        self.assertIn("kernel/src/fs/filesystems/alpha/orphan.cpp", result.stdout)
        self.assertNotIn("alpha/built.cpp", result.stdout)

    def test_absolute_variable_prefix_still_matches(self):
        self.add_source("beta/beta.cpp",
                        "${ASTIA_KERNEL_SOURCE_DIR}/src/fs/filesystems/beta/beta.cpp")

        self.assertEqual(self.run_checker().returncode, 0)

    def test_reference_in_a_cmake_module_counts(self):
        self.add_source("gamma/gamma.cpp")
        (self.root / "sources.cmake").write_text(
            "set(SOURCES ${CMAKE_SOURCE_DIR}/kernel/src/fs/filesystems/gamma/gamma.cpp)\n")

        self.assertEqual(self.run_checker().returncode, 0)

    def test_non_source_files_are_ignored(self):
        self.add_source("delta/notes.md")
        self.add_source("delta/header.hpp")

        self.assertEqual(self.run_checker().returncode, 0)

    def test_uncompiled_sources_reports_paths(self):
        source = self.add_source("epsilon/epsilon.cc")

        self.assertEqual(checker.uncompiled_sources(self.root), [source])


if __name__ == "__main__":
    unittest.main()
