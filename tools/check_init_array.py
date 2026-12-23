#!/usr/bin/env python3
"""Fail when a kernel image gains an unreviewed static constructor."""
from __future__ import annotations

import argparse
from collections import Counter
import os
import re
import subprocess


def run(*args: str) -> str:
    return subprocess.check_output(args, text=True, stderr=subprocess.STDOUT)


def tool(name: str) -> str:
    return os.environ.get(name.upper().replace("-", "_"), name)


def section_size(image: str) -> int | None:
    for line in run(tool("llvm-readelf"), "-SW", image).splitlines():
        match = re.match(
            r"\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+\S+\s+\S+\s+([0-9a-fA-F]+)",
            line,
        )
        if match is None or match.group(1) != ".init_array":
            continue
        return int(match.group(2), 16)
    return None


def init_addresses(image: str, size: int) -> list[int]:
    if size == 0:
        return []
    header = run(tool("llvm-readelf"), "-h", image)
    little = "little endian" in header.lower()
    width = 8 if "ELF64" in header else 4
    raw = bytearray()
    for line in run(tool("llvm-objdump"), "-s", "-j", ".init_array", image).splitlines():
        fields = line.split()
        if not fields or not re.fullmatch(r"[0-9a-fA-F]+", fields[0]):
            continue
        for field in fields[1:]:
            if re.fullmatch(r"[0-9a-fA-F]{8}", field):
                raw.extend(bytes.fromhex(field))
    raw = raw[:size]
    if len(raw) % width:
        raise ValueError(".init_array size is not pointer aligned")
    order = "little" if little else "big"
    return [int.from_bytes(raw[i : i + width], order) for i in range(0, len(raw), width)]


def symbols(image: str) -> dict[int, str]:
    result: dict[int, str] = {}
    for line in run(tool("llvm-nm"), "--numeric-sort", "--no-demangle", image).splitlines():
        fields = line.split(maxsplit=2)
        if len(fields) == 3:
            try:
                result[int(fields[0], 16)] = fields[2]
            except ValueError:
                pass
    return result


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("image")
    parser.add_argument("allowlist")
    args = parser.parse_args()
    allowed = [
        line.strip()
        for line in open(args.allowlist, encoding="utf-8")
        if line.strip() and not line.lstrip().startswith("#")
    ]
    size = section_size(args.image)
    if size is None:
        # No .init_array output section at all: the linker dropped the empty
        # section, so the image has no dynamic initializers.
        size = 0
    addresses = init_addresses(args.image, size)
    names = symbols(args.image)
    actual = [names.get(address, f"<unnamed 0x{address:x}>") for address in addresses]
    actual_counts = Counter(actual)
    allowed_counts = Counter(allowed)
    unexpected = sorted((actual_counts - allowed_counts).elements())
    missing = sorted((allowed_counts - actual_counts).elements())
    if unexpected:
        print("unexpected .init_array entries:")
        print("\n".join(f"  {name}" for name in unexpected))
    if missing:
        print("warning: allowlisted entries not present:")
        print("\n".join(f"  {name}" for name in missing))
    if unexpected:
        return 1
    print(f".init_array: {len(actual)} reviewed entries")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
