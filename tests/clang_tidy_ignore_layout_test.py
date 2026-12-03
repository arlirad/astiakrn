#!/usr/bin/env python3
"""Guard the clang-tidy ignore lists against layout drift.

The checker runs in two layouts: the monorepo, where sources are under
``kernel/``, and the standalone kernel checkout, where they are not.  The
ignore lists are written without the prefix and matched through
``source_path_key``.  This test pins that contract: if the prefix comes back
into the lists, or the normaliser stops stripping it, the standalone checkout
silently reports architecture-specific and fixture sources as "missing compile
database entries" again.
"""
import importlib.util
import pathlib
import sys


def load(path):
    spec = importlib.util.spec_from_file_location("clang_tidy_checker", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main():
    checker = load(pathlib.Path(sys.argv[1]))

    key = checker.source_path_key
    assert key("kernel/src/kmain.cpp") == "src/kmain.cpp"
    assert key("src/kmain.cpp") == "src/kmain.cpp"
    assert key("kernel/tests/init_libc.c") == "tests/init_libc.c"
    assert key("tests/init_libc.c") == "tests/init_libc.c"
    assert key("kernel/") == ""
    assert key("") == ""

    for entry in checker.UNSUPPORTED_PREFIXES:
        assert not entry.startswith("kernel/"), entry
    for entry in checker.UNSUPPORTED_FILES:
        assert not entry.startswith("kernel/"), entry

    unsupported = [
        "src/arch/aarch64/port.cpp",
        "src/test/selftest_aarch64.cpp",
        "tests/init_libc.c",
        "tests/module_lifecycle_fixture.cpp",
    ]
    for path in unsupported:
        assert key(path).startswith(checker.UNSUPPORTED_PREFIXES) or \
            key(path) in checker.UNSUPPORTED_FILES, path
        assert key("kernel/" + path).startswith(checker.UNSUPPORTED_PREFIXES) or \
            key("kernel/" + path) in checker.UNSUPPORTED_FILES, path

    assert not key("src/proc/scheduler.cpp").startswith(checker.UNSUPPORTED_PREFIXES)
    assert key("src/proc/scheduler.cpp") not in checker.UNSUPPORTED_FILES


if __name__ == "__main__":
    main()
