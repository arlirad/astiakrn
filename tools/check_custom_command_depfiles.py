#!/usr/bin/env python3
"""Reject add_custom_command compile steps that lack a DEPFILE.

The scan is textual and deliberately narrow: it only looks at an
add_custom_command block's COMMAND arguments, so link and archive steps that
consume objects (and commands that only pass a compiler through an
environment assignment such as CC=...) are ignored.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys
import tempfile

OPEN_RE = re.compile(r"add_custom_command\s*\(")
COMMAND_RE = re.compile(r"(?<![\w-])COMMAND(?![\w-])")
STOP_RE = re.compile(
    r"(?<![\w-])"
    r"(?:DEPENDS|COMMENT|VERBATIM|BYPRODUCTS|WORKING_DIRECTORY|"
    r"COMMAND_EXPAND_LISTS|USES_TERMINAL|DEPFILE|JOB_POOL)"
    r"(?![\w-])"
)
COMPILER_RE = re.compile(
    r"\$\{(?:CMAKE_C_COMPILER|CMAKE_CXX_COMPILER|ASTIA_[A-Z0-9_]*COMPILER)\}"
    r"|\bclang\+\+(?=\s|$)"
    r"|\bclang(?=\s|$)"
    r"|\bgcc(?=\s|$)"
    r"|\bg\+\+(?=\s|$)"
    r"|\bcc(?=\s|$)"
    r"|\bc\+\+(?=\s|$)"
)
ASSIGNMENT_RE = re.compile(r"\b(?:CC|CXX|LD|AR|CPP)=\S+")
SOURCE_RE = re.compile(r"(?<![\w.-])[^\s\"'();]+\.(?:c|cc|cpp|cxx)(?=[\s\"'();]|$)")
DEPFILE_RE = re.compile(r"(?<![\w-])DEPFILE(?![\w-])")


def strip_comments(text: str) -> str:
    return re.sub(r"#[^\n]*", "", text)


def iter_blocks(text: str):
    for match in OPEN_RE.finditer(text):
        index = match.end()
        depth = 1
        while index < len(text) and depth:
            if text[index] == "(":
                depth += 1
            elif text[index] == ")":
                depth -= 1
            index += 1
        line = text.count("\n", 0, match.start()) + 1
        yield line, text[match.start():index]


def command_arguments(block: str) -> str:
    match = COMMAND_RE.search(block)
    if not match:
        return ""
    rest = block[match.end():]
    stop = STOP_RE.search(rest)
    return rest[: stop.start()] if stop else rest


def scan_file(path: pathlib.Path):
    text = strip_comments(path.read_text(errors="replace"))
    violations = []
    for line, block in iter_blocks(text):
        command = ASSIGNMENT_RE.sub("", command_arguments(block))
        if not COMPILER_RE.search(command):
            continue
        source = SOURCE_RE.search(command)
        if not source:
            continue
        if DEPFILE_RE.search(block):
            continue
        violations.append(
            f"{path}:{line}: compiles {source.group(0)} without DEPFILE"
        )
    return violations


def iter_cmake_files(root: pathlib.Path):
    for path in sorted(root.rglob("*")):
        if not path.is_file():
            continue
        if path.name != "CMakeLists.txt" and path.suffix != ".cmake":
            continue
        if any(part.startswith("build") or part == ".worktrees" for part in path.parts):
            continue
        if "third_party" in path.parts:
            continue
        yield path


def scan(roots) -> list[str]:
    violations = []
    for root in roots:
        path = pathlib.Path(root)
        if path.is_file():
            violations.extend(scan_file(path))
        else:
            for cmake_file in iter_cmake_files(path):
                violations.extend(scan_file(cmake_file))
    return violations


BAD = """\
add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/bad.o
        COMMAND ${CMAKE_CXX_COMPILER} -c ${CMAKE_CURRENT_SOURCE_DIR}/bad.cpp
                -o ${CMAKE_CURRENT_BINARY_DIR}/bad.o
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bad.cpp
        COMMENT "no depfile"
        VERBATIM)
"""

GOOD = """\
add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/good.o
        COMMAND ${CMAKE_CXX_COMPILER} -c ${CMAKE_CURRENT_SOURCE_DIR}/good.cpp
                -o ${CMAKE_CURRENT_BINARY_DIR}/good.o
        DEPFILE ${CMAKE_CURRENT_BINARY_DIR}/good.o.d
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/good.cpp
        COMMENT "has depfile"
        VERBATIM)

add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/prog
        COMMAND ${CMAKE_CXX_COMPILER} a.o b.o -o ${CMAKE_CURRENT_BINARY_DIR}/prog
        DEPENDS a.o b.o
        COMMENT "link only"
        VERBATIM)

add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/lib.a
        COMMAND ${CMAKE_AR} rcs ${CMAKE_CURRENT_BINARY_DIR}/lib.a a.o b.o
        DEPENDS a.o b.o
        COMMENT "archive only"
        VERBATIM)

add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/image
        COMMAND ${CMAKE_COMMAND} -E env CC=${CMAKE_C_COMPILER}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/build.sh
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/probe.c
        COMMENT "compiler passed through the environment"
        VERBATIM)
"""


def self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="astia-depfile-guard-") as tmp:
        root = pathlib.Path(tmp)
        good = root / "good"
        bad = root / "bad"
        good.mkdir()
        bad.mkdir()
        (good / "CMakeLists.txt").write_text(GOOD)
        (bad / "CMakeLists.txt").write_text(BAD)
        good_violations = scan([good])
        bad_violations = scan([bad])
    if good_violations:
        print("self-test: good tree was rejected", file=sys.stderr)
        for violation in good_violations:
            print(f"  {violation}", file=sys.stderr)
        return 1
    if not bad_violations:
        print("self-test: negative control was accepted", file=sys.stderr)
        return 1
    print("self-test: passed (negative control rejected, link/archive accepted)")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("roots", nargs="*", default=["."])
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    violations = scan(args.roots)
    for violation in violations:
        print(violation, file=sys.stderr)
    if violations:
        print(f"{len(violations)} custom command(s) missing DEPFILE", file=sys.stderr)
        return 1
    print("custom command depfiles: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
