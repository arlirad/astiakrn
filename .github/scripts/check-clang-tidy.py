#!/usr/bin/env python3

import argparse
import concurrent.futures
import json
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile


SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp"}
COMPILE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx"}
UNSUPPORTED_PREFIXES = (
    "src/arch/aarch64/",
    "src/arch/ppc/",
    "src/boot/aarch64-virt/",
    "src/boot/ppc-virt/",
    "src/plat/aarch64-virt/",
    "src/arch/armv7/",
    "src/boot/armv7-virt/",
    "src/plat/armv7-virt/",
    # The i686 port is built by its own ARCH configure; the CI tidy job
    # configures x86_64, so these sources never appear in its compile
    # database.
    "src/arch/i686/",
    "src/boot/i686-pc/",
    "src/plat/i686-pc/",
    # The CI compile database is the x86_64 kernel configuration, so the
    # standalone MIPS Malta bring-up sources have no entries either.
    "src/arch/mips/",
    "src/boot/mips-malta/",
    "src/plat/mips-malta/",
    "src/arch/mips64/",
    "src/boot/malta/",
    "src/plat/malta/",
    "src/plat/ppc-e500/",
    "src/arch/ppc64/",
    "src/boot/pseries/",
    "src/plat/pseries/",
    "src/arch/riscv64/",
    "src/boot/riscv64-virt/",
    "src/plat/riscv64-virt/",
    "src/arch/riscv32/",
    "src/boot/riscv32-virt/",
    "src/plat/riscv32-virt/",
    "src/arch/sparc/",
    "src/boot/sparc-sun4m/",
    "src/plat/sparc-sun4m/",
    "src/arch/sparc64/",
    "src/boot/sparc64-sun4u/",
    "src/plat/sparc64-sun4u/",
)
UNSUPPORTED_FILES = {
    # Moved to src/arch/x86-common in the shared-x86 extraction; a PR whose
    # base predates the move still lists them as changed.
    "src/arch/x86_64/irq/pic.cpp",
    "src/arch/x86_64/irq/pit.cpp",
    "src/gfx/aarch64_stub.cpp",
    "src/gfx/armv7_stub.cpp",
    "src/gfx/i686_stub.cpp",
    "src/gfx/ppc_stub.cpp",
    "src/gfx/ppc64_stub.cpp",
    "tests/frame_allocator_32_test.cpp",
    "src/test/selftest_aarch64.cpp",
    "tests/public_header_alone.cpp",
    "tests/pipe_api_test.cpp",
    "tests/module_symbols.cpp",
    "tests/module_priority_overflow_fixture.cpp",
    "tests/module_priority_malformed_fixture.cpp",
    "tests/module_priority_init_trailing_dot_fixture.cpp",
    "tests/module_priority_fini_trailing_dot_fixture.cpp",
    "tests/module_lifecycle_priority_fixture.cpp",
    "tests/module_lifecycle_no_fini_fixture.cpp",
    "tests/module_lifecycle_limit_fixture.cpp",
    "tests/module_lifecycle_fixture.cpp",
    "tests/module_lifecycle_dso_fixture.cpp",
    "tests/module_lifecycle_atexit_fixture.cpp",
    "tests/init_user.c",
    "tests/dyn_libc.c",
    "tests/interp_dlopen.c",
    "tests/fixture_base.c",
    "tests/fixture_lib.c",
    "tests/init_libc.c",
    "tests/interp_link.c",
    "tests/fixture_ifunc.c",
    "tests/interp_ifunc.c",
    "tests/interp_relro.c",
    "tests/fixture_dynamic_tls.c",
    "tests/interp_dyntls.c",
    "tests/fixture_versions.c",
    "tests/interp_ver.c",
    "tests/fixture_badver.c",
    "tests/interp_badver.c",
    "tests/fixture_exec.c",
    "tests/support/file_host.cpp",
}


def source_path_key(path):
    """Ignore-list key for a repository-relative path.

    The same checker runs in the monorepo (``kernel/src/...``) and in the
    standalone kernel checkout (``src/...``), so the lists are written without
    the ``kernel/`` prefix and matched after dropping it here.  Keeping one
    convention matters: with the prefix baked into the lists, a standalone
    checkout silently failed to exclude architecture-specific and
    deliberately-malformed fixture sources, and the tidy gate reported them as
    "missing compile database entries" instead.
    """
    return path[len("kernel/"):] if path.startswith("kernel/") else path

# Fixtures that are compiled by an `add_custom_command` recipe never appear in
# the compilation database: they are built with bespoke flags (freestanding,
# -nostdlib, custom linkers) by design.  Detect them from the build files
# instead of keeping a hand-maintained deny list that every new fixture has to
# extend.  The helper functions below expand to add_custom_command recipes, so
# their sources are just as absent from the database.
CUSTOM_COMMAND_PATTERN = re.compile(
    r"(?:add_custom_command|astia_add_host_unit|astia_add_module_object"
    r"|astia_ps2_add_unit|astia_nvme_add_variant)"
    r"\s*\(((?:[^()]|\([^()]*\))*)\)",
    re.S,
)
SOURCE_LIST_PATTERN = re.compile(
    r"set\s*\(\s*ASTIA_\w+_SOURCES\s+((?:[^()]|\([^()]*\))*)\)", re.S
)
_CUSTOM_COMMAND_CACHE: dict[str, set[str]] = {}


def custom_command_sources(root: pathlib.Path) -> set[str]:
    key = str(root)
    cached = _CUSTOM_COMMAND_CACHE.get(key)
    if cached is not None:
        return cached
    sources: set[str] = set()
    for cmake in root.rglob("CMakeLists.txt"):
        try:
            text = cmake.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        try:
            directory = str(cmake.parent.relative_to(root))
        except ValueError:
            continue
        for block in CUSTOM_COMMAND_PATTERN.findall(text):
            for prefix in (
                "${CMAKE_CURRENT_SOURCE_DIR}/",
                "${CMAKE_SOURCE_DIR}/",
                "${ASTIA_KERNEL_SOURCE_DIR}/",
            ):
                block = block.replace(prefix, "")
            for match in re.finditer(r"[\w./+-]+\.(?:cpp|cc|c)", block):
                sources.add(str(pathlib.PurePosixPath(directory) / match.group(0)))
        for block in SOURCE_LIST_PATTERN.findall(text):
            for match in re.finditer(r"[\w./+-]+\.(?:cpp|cc|c)", block):
                sources.add(str(pathlib.PurePosixPath(directory) / match.group(0)))
    _CUSTOM_COMMAND_CACHE[key] = sources
    return sources
CONFIG = pathlib.Path(__file__).with_name("clang-tidy-config.yml").resolve()
HEADER_FILTER = r"(^|/)kernel/(include|src|tests)/"
SKIPPED_COMPILE_COMMAND = re.compile(
    r"(?ims)^Skipping\s+.+?(?:\s*[:.]\s*|\s+)"
    r"Compile\s+command\s+not\s+found\s*\.\s*$"
)
UNIT_OK = "ok"
UNIT_FAILED = "failed"
UNIT_TIMEOUT = "timeout"


def git(args, root):
    return subprocess.check_output(["git", *args], cwd=root)


def decode_path(raw):
    text = raw.decode("utf-8", "surrogateescape") if isinstance(raw, bytes) else raw
    if not (text.startswith('"') and text.endswith('"')):
        return text
    data = bytearray()
    escapes = {
        "a": 7,
        "b": 8,
        "t": 9,
        "n": 10,
        "v": 11,
        "f": 12,
        "r": 13,
        "\\": 92,
        '"': 34,
    }
    i = 1
    while i < len(text) - 1:
        char = text[i]
        if char != "\\":
            data.extend(char.encode("utf-8", "surrogateescape"))
            i += 1
        else:
            i += 1
            if i >= len(text) - 1:
                raise ValueError("invalid quoted path")
            char = text[i]
            if char in escapes:
                data.append(escapes[char])
                i += 1
            elif char in "01234567":
                match = re.match(r"[0-7]{1,3}", text[i:])
                data.append(int(match.group(0), 8))
                i += len(match.group(0))
            else:
                raise ValueError(f"invalid path escape: {char!r}")
    return data.decode("utf-8", "surrogateescape")


def status_entries(data):
    fields = data.split(b"\0")
    entries = []
    i = 0
    while i < len(fields) and fields[i]:
        status = fields[i].decode("ascii")
        i += 1
        if status[0] in "RC":
            if i + 1 >= len(fields):
                raise ValueError("truncated rename status")
            i += 1
        if i >= len(fields):
            raise ValueError("truncated status output")
        entries.append((status, decode_path(fields[i])))
        i += 1
    return entries


def changed_ranges(diff):
    result = {}
    path = None
    in_hunks = False
    expect_header = False
    for line in diff.splitlines():
        if line.startswith("diff --git "):
            path = None
            in_hunks = False
            expect_header = False
            continue
        if in_hunks:
            match = re.match(r"^@@ .* \+(\d+)(?:,(\d+))?", line)
            if match:
                start, count = int(match[1]), int(match[2] or 1)
                if count:
                    result[path].append([start, start + count - 1])
            continue
        if line.startswith("--- "):
            expect_header = True
            continue
        if expect_header and line.startswith("+++ "):
            raw_path = line[4:]
            if raw_path.endswith("\t"):
                raw_path = raw_path[:-1]
            raw_path = decode_path(raw_path)
            path = raw_path[2:] if raw_path.startswith(("a/", "b/")) else raw_path
            if pathlib.PurePosixPath(path).suffix.lower() not in SOURCE_SUFFIXES:
                path = None
            elif path not in result:
                result[path] = []
            expect_header = False
            continue
        if path and line.startswith("@@ "):
            in_hunks = True
            match = re.match(r"^@@ .* \+(\d+)(?:,(\d+))?", line)
            if match:
                start, count = int(match[1]), int(match[2] or 1)
                if count:
                    result[path].append([start, start + count - 1])
    return result


def compile_db(build, root, source_prefix="kernel"):
    with (pathlib.Path(build) / "compile_commands.json").open(
        encoding="utf-8"
    ) as stream:
        entries = json.load(stream)
    root = pathlib.Path(root).resolve()
    source_root = (
        (root / source_prefix).resolve() if source_prefix else root
    )
    result = {}
    outputs = {}
    normalized = []
    for entry in entries:
        directory = pathlib.Path(entry.get("directory", root))
        if not directory.is_absolute():
            directory = root / directory
        directory = directory.resolve()
        file = pathlib.Path(entry["file"])
        file = (
            (directory / file).resolve() if not file.is_absolute() else file.resolve()
        )
        if file.suffix.lower() not in COMPILE_SUFFIXES or not file.is_file():
            continue
        try:
            file.relative_to(source_root)
        except ValueError:
            continue
        normalized_entry = dict(entry)
        normalized_entry["directory"] = str(directory)
        normalized_entry["file"] = str(file)
        normalized.append(normalized_entry)
        result[str(file)] = str(file)
        output = entry.get("output")
        if output:
            object_path = pathlib.Path(output)
            if not object_path.is_absolute():
                object_path = directory / object_path
            outputs[str(object_path.resolve())] = str(file)
    normalized_build = tempfile.TemporaryDirectory(prefix="clang-tidy-db-")
    (pathlib.Path(normalized_build.name) / "compile_commands.json").write_text(
        json.dumps(normalized), encoding="utf-8"
    )
    return result, normalized_build, outputs


def header_dependents(build, outputs, headers):
    """Translation units whose last build depended on any changed header.

    The compile database has every target (tests and the cross-target test tree
    included).  Analyzing all of it for one header edit is thousands of
    clang-tidy runs; Ninja already knows the dependency graph, so use it.
    Returns None when Ninja or its dependency database is unavailable and the
    caller should fall back to the full database.
    """
    ninja = shutil.which("ninja")
    if ninja is None:
        return None
    try:
        result = subprocess.run(
            [ninja, "-C", build, "-t", "deps"],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="strict",
            timeout=120,
        )
    except (OSError, UnicodeError, subprocess.SubprocessError):
        return None
    if result.returncode != 0:
        return None
    wanted = {str(pathlib.Path(header).resolve()) for header in headers}
    build_path = pathlib.Path(build).resolve()
    selected = set()
    current = None
    for line in result.stdout.splitlines():
        if not line:
            continue
        if line[0] != " ":
            object_path = pathlib.Path(line.split(":", 1)[0])
            if not object_path.is_absolute():
                object_path = build_path / object_path
            current = str(object_path.resolve())
            continue
        if current is None:
            continue
        dependency = pathlib.Path(line.strip())
        if not dependency.is_absolute():
            dependency = build_path / dependency
        if str(dependency.resolve()) in wanted:
            source = outputs.get(current)
            if source is not None:
                selected.add(source)
    return selected


def line_filter_entries(root, path, lines):
    absolute = str((pathlib.Path(root) / path).resolve())
    return [
        {"name": path, "lines": lines},
        {"name": absolute, "lines": lines},
    ]


def analyze(args, source, line_filter, timeout=None):
    budget = args.timeout if timeout is None else timeout
    command = [
        args.clang_tidy,
        f"-line-filter={json.dumps(line_filter, separators=(',', ':'))}",
        f"-config-file={CONFIG}",
        f"-header-filter={HEADER_FILTER}",
        f"-p={args.build}",
        source,
    ]
    try:
        result = subprocess.run(
            command,
            cwd=args.root,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="strict",
            timeout=budget,
        )
    except subprocess.TimeoutExpired:
        return (
            source,
            UNIT_TIMEOUT,
            f"clang-tidy timed out for {source} after {budget} seconds\n",
        )
    except (OSError, UnicodeError) as error:
        return (
            source,
            UNIT_FAILED,
            f"clang-tidy invocation failed for {source}: {error}\n",
        )
    output = result.stdout + result.stderr
    if result.returncode == 0 and SKIPPED_COMPILE_COMMAND.search(output):
        return source, UNIT_FAILED, output
    return source, UNIT_OK if result.returncode == 0 else UNIT_FAILED, output


def filter_chunks(line_filter, budget):
    """Split the line filter so each invocation stays under the argument limit.

    Linux rejects a single argv entry larger than MAX_ARG_STRLEN (128 KiB), and
    a whitespace-wide change can produce a filter well above that. Each chunk is
    a complete, valid filter; running a translation unit once per chunk yields
    the same diagnostics as one run with the unsplit filter.
    """
    chunks = []
    current = []
    size = 2
    for entry in line_filter:
        encoded = len(json.dumps(entry, separators=(",", ":")).encode("utf-8")) + 1
        if current and size + encoded > budget:
            chunks.append(current)
            current = []
            size = 2
        current.append(entry)
        size += encoded
    if current or not chunks:
        chunks.append(current)
    return chunks


def emit(source, output):
    if output.strip():
        print(f"===== {source} =====\n{output}", end="")


def run_units(args, units, line_filter):
    failure = False
    timeouts = []
    chunks = filter_chunks(line_filter, args.line_filter_budget)
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = {
            pool.submit(analyze, args, unit, chunk): (unit, chunk)
            for chunk in chunks
            for unit in units
        }
        for future in concurrent.futures.as_completed(futures):
            source, status, output = future.result()
            emit(source, output)
            if status == UNIT_TIMEOUT:
                timeouts.append(futures[future])
            elif status != UNIT_OK:
                failure = True
    for source, chunk in timeouts:
        print(
            f"clang-tidy: retrying {source} serially with a "
            f"{args.timeout_retry} second budget after a "
            f"{args.timeout} second timeout"
        )
        source, status, output = analyze(args, source, chunk, args.timeout_retry)
        emit(source, output)
        if status == UNIT_TIMEOUT:
            print(
                f"clang-tidy: timeout for {source}: the parallel attempt exceeded "
                f"{args.timeout} seconds and the serial retry exceeded "
                f"{args.timeout_retry} seconds; treating it as a timeout, "
                f"not a diagnostic",
                file=sys.stderr,
            )
            failure = True
        elif status != UNIT_OK:
            failure = True
    return int(failure)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", required=True)
    parser.add_argument("--head", required=True)
    parser.add_argument("--build", required=True)
    parser.add_argument("--root", default=".")
    parser.add_argument(
        "--source-prefix",
        default="kernel",
        help=(
            "analyze only compilation database entries under this root prefix; "
            "empty means the whole root (standalone component repositories)"
        ),
    )
    parser.add_argument("--clang-tidy", required=True)
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument(
        "--timeout-retry",
        type=int,
        default=None,
        help=(
            "per-TU timeout in seconds for the serial retry after a timeout "
            "(default: 4x --timeout, at least 600)"
        ),
    )
    parser.add_argument("--line-filter-budget", type=int, default=90000)
    args = parser.parse_args()
    if args.timeout_retry is None:
        args.timeout_retry = max(args.timeout * 4, 600)
    args.root = str(pathlib.Path(args.root).resolve())
    if not pathlib.Path(args.build).is_absolute():
        args.build = str((pathlib.Path(args.root) / args.build).resolve())
    if (
        args.jobs < 1
        or args.timeout < 1
        or args.timeout_retry < 1
        or args.line_filter_budget < 256
        or not CONFIG.is_file()
    ):
        print("clang-tidy: invalid settings or missing trusted config", file=sys.stderr)
        return 1
    normalized_build = None
    try:
        status = status_entries(
            git(
                [
                    "diff",
                    "--name-status",
                    "-z",
                    "--diff-filter=ACMRT",
                    args.base,
                    args.head,
                    "--",
                    args.source_prefix or ".",
                ],
                args.root,
            )
        )
        diff = git(
            [
                "diff",
                "--unified=0",
                "--no-color",
                "--no-ext-diff",
                args.base,
                args.head,
                "--",
                args.source_prefix or ".",
            ],
            args.root,
        ).decode("utf-8", "strict")
        ranges = changed_ranges(diff)
        real_build = args.build
        db, normalized_build, outputs = compile_db(
            args.build, args.root, args.source_prefix
        )
        args.build = normalized_build.name
    except (
        OSError,
        UnicodeError,
        ValueError,
        TypeError,
        KeyError,
        json.JSONDecodeError,
        subprocess.CalledProcessError,
    ) as error:
        print(f"clang-tidy: failed to prepare analysis: {error}", file=sys.stderr)
        return 1
    relevant = [
        (status, path)
        for status, path in status
        if pathlib.PurePosixPath(path).suffix.lower() in SOURCE_SUFFIXES
    ]
    if not relevant:
        smoke = None
        for candidate in ("kernel/src/kmain.cpp", "src/kmain.cpp"):
            resolved = str((pathlib.Path(args.root) / candidate).resolve())
            if resolved in db:
                smoke = (candidate, resolved)
                break
        if smoke is None:
            print("clang-tidy: empty diff; nothing to analyze")
            return 0
        relative, absolute = smoke
        lines = len(pathlib.Path(absolute).read_text(encoding="utf-8").splitlines())
        print("clang-tidy: empty diff; running smoke analysis")
        return run_units(
            args,
            [absolute],
            line_filter_entries(args.root, relative, [[1, max(lines, 1)]]),
        )
    sources = []
    missing_sources = []
    headers = []
    for entry_status, path in relevant:
        if path not in ranges or not ranges[path]:
            # A pure rename (R100) has identical contents; there is no
            # changed line range to filter, and no code to analyze.  Treat
            # the move as covered by the analysis of the old path.
            if entry_status == "R100":
                print(f"clang-tidy: pure rename not analyzed: {path}")
            continue
        if pathlib.PurePosixPath(path).suffix.lower() not in COMPILE_SUFFIXES:
            headers.append(path)
            continue
        absolute = str((pathlib.Path(args.root) / path).resolve())
        if not pathlib.Path(absolute).is_file():
            # Deleted at the checked-out head (a branch behind main): there is
            # nothing to analyze and no compile database entry can exist.
            print(f"clang-tidy: source absent at head: {path}")
            continue
        if absolute in db:
            sources.append((path, absolute))
        elif (source_path_key(path).startswith(UNSUPPORTED_PREFIXES) or
              source_path_key(path) in UNSUPPORTED_FILES):
            print(f"clang-tidy: explicitly unsupported source: {path}")
        elif path in custom_command_sources(pathlib.Path(args.root)):
            print(f"clang-tidy: custom-command source not analyzed: {path}")
        else:
            missing_sources.append(path)
    if missing_sources:
        print(
            f"clang-tidy: missing compile database entries: {missing_sources!r}",
            file=sys.stderr,
        )
        return 1
    failed = 0
    if sources:
        filt = [
            entry
            for path, _ in sources
            for entry in line_filter_entries(args.root, path, ranges[path])
        ]
        failed |= run_units(args, [source for _, source in sources], filt)
    if headers:
        if not db:
            print(
                "clang-tidy: no translation units for changed headers", file=sys.stderr
            )
            return 1
        filt = [
            entry
            for path in headers
            for entry in line_filter_entries(args.root, path, ranges[path])
        ]
        dependents = header_dependents(
            real_build,
            outputs,
            [str((pathlib.Path(args.root) / path).resolve()) for path in headers],
        )
        if dependents is None:
            units = list(db.values())
            print(f"clang-tidy: checking {len(units)} translation units for changed headers")
        else:
            units = sorted(unit for unit in dependents if unit in db)
            if not units:
                print("clang-tidy: no translation units include the changed headers")
                return 0
            print(
                f"clang-tidy: checking {len(units)} of {len(db)} "
                "translation units for changed headers"
            )
        failed |= run_units(args, units, filt)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
