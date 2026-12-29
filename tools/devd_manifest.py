#!/usr/bin/env python3
"""Compile per-module manifests into the devd device index.

Every loadable module may keep a ``module.yaml`` next to its sources.  An
external module repository keeps it at the checkout root (``astiamod-foo/
module.yaml``); a module tree scanned with ``--modules`` may also keep each
manifest in ``<module>/module.yaml``.  devd never parses YAML at runtime: the
build validates the manifests and emits one line-oriented index that the daemon
reads without a YAML parser.

A manifest describes what the module can be loaded for:

    name: nvme            # required, must equal the module directory name
    load: nvme.km         # optional, defaults to <name>.km
    autoload: true        # optional, defaults to true
    priority: 50          # optional, defaults to 0; higher wins a conflict
    depends:              # optional, loaded before the module
      - blk
    provides:             # optional, capabilities other components may load
      - fs:ext4
    match:                # required when autoload is true
      - bus: pci
        class: 0x01
        subclass: 0x08
        prog-if: 0x02
      - bus: usb
        vendor: 0x0bda
        device: 0x8176
        class: 0xff
      - modalias: "pci:v*d*sv*sd*bc01sc08i02"

``match`` entries are alternatives.  Omitted fields are wildcards; ``modalias``
is exclusive with the structured fields.  The kernel driver's own ``match()``
stays authoritative - a manifest only decides when devd tries to load a module.

The index format is one record per line, whitespace separated key=value pairs:

    # astia devd index v1
    module name=nvme load=nvme.km autoload=1 priority=50 depends=
    match name=nvme bus=pci class=0x01 subclass=0x08 prog-if=0x02

Only the YAML subset the manifests need is accepted: comments, block mappings,
block sequences, quoted or plain scalars, decimal and ``0x`` integers, booleans
and null.  Tabs, anchors, flow collections and multi-document files are
rejected, so a manifest cannot silently mean something else.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

MANIFEST_NAME = "module.yaml"
INDEX_VERSION = "# astia devd index v1"

MODULE_KEYS = frozenset(
    {"name", "load", "autoload", "priority", "depends", "provides", "match"}
)
MATCH_KEYS = frozenset(
    {"bus", "vendor", "device", "class", "subclass", "prog-if", "modalias"}
)
BUSES = frozenset({"pci", "usb", "platform"})

NAME_PATTERN = re.compile(r"^[A-Za-z0-9._-]+$")
LOAD_PATTERN = re.compile(r"^[A-Za-z0-9._-]+$")
MODALIAS_PATTERN = re.compile(r"^[A-Za-z0-9._:*?\[\]!+/-]+$")
CAPABILITY_PATTERN = re.compile(r"^[A-Za-z0-9._:-]+$")

U16_FIELDS = ("vendor", "device")
U8_FIELDS = ("class", "subclass", "prog-if")


class ManifestError(Exception):
    """A manifest that cannot be parsed or does not follow the schema."""


def _strip_comment(line: str) -> str:
    quote = None

    for index, character in enumerate(line):
        if quote is not None:
            if character == quote:
                quote = None
        elif character in "'\"":
            quote = character
        elif character == "#" and (index == 0 or line[index - 1] in " \t"):
            return line[:index]

    return line


def _scalar(text: str, where: str):
    text = text.strip()

    if not text:
        return None

    if text[0] in "'\"":
        if len(text) < 2 or text[-1] != text[0]:
            raise ManifestError(f"{where}: unterminated quoted scalar")

        body = text[1:-1]

        if text[0] == "'":
            return body.replace("''", "'")

        escapes = {"\\\\": "\\", '\\"': '"', "\\n": "\n", "\\t": "\t", "\\r": "\r"}
        result = []
        index = 0

        while index < len(body):
            if body[index] == "\\" and body[index : index + 2] in escapes:
                result.append(escapes[body[index : index + 2]])
                index += 2
            else:
                result.append(body[index])
                index += 1

        return "".join(result)

    if text == "true":
        return True

    if text == "false":
        return False

    if text in ("null", "~"):
        return None

    if re.fullmatch(r"0[xX][0-9a-fA-F]+", text):
        return int(text, 16)

    if re.fullmatch(r"[0-9]+", text):
        return int(text, 10)

    return text


def _looks_like_mapping(text: str) -> bool:
    colon = text.find(":")

    return colon >= 0 and (colon + 1 == len(text) or text[colon + 1] == " ")


class _Parser:
    def __init__(self, lines):
        self.lines = lines
        self.index = 0

    def peek(self):
        return self.lines[self.index] if self.index < len(self.lines) else None

    def parse_block(self, min_indent: int):
        line = self.peek()

        if line is None or line[0] < min_indent:
            return None

        indent = line[0]

        return (
            self.parse_sequence(indent)
            if line[1].startswith("- ")
            else self.parse_mapping(indent)
        )

    def parse_mapping(self, indent: int) -> dict:
        result = {}

        while (line := self.peek()) is not None and line[0] == indent:
            _, content, number = line

            if content.startswith("- "):
                break

            key, separator, rest = content.partition(":")

            if not separator or not key.strip():
                raise ManifestError(f"line {number}: expected 'key: value'")

            key = key.strip()

            if key in result:
                raise ManifestError(f"line {number}: duplicate key '{key}'")

            self.index += 1

            if rest.strip():
                result[key] = _scalar(rest, f"line {number}")
            else:
                result[key] = self.parse_block(indent + 1)

        return result

    def parse_sequence(self, indent: int) -> list:
        result = []

        while (line := self.peek()) is not None and line[0] == indent:
            _, content, number = line

            if not content.startswith("- "):
                break

            rest = content[2:].strip()

            if not rest:
                raise ManifestError(f"line {number}: empty sequence item")

            if _looks_like_mapping(rest):
                # Re-frame "- key: value" as the first line of a nested map;
                # the remaining lines of the item are indented to match.
                self.lines[self.index] = (indent + 2, rest, number)
                result.append(self.parse_mapping(indent + 2))
            else:
                self.index += 1
                result.append(_scalar(rest, f"line {number}"))

        return result


def parse_yaml(text: str):
    lines = []

    for number, raw in enumerate(text.splitlines(), 1):
        stripped = _strip_comment(raw).rstrip()

        if not stripped.strip():
            continue

        leading = stripped[: len(stripped) - len(stripped.lstrip())]

        if "\t" in leading:
            raise ManifestError(f"line {number}: tabs are not allowed")

        indent = len(leading)

        lines.append((indent, stripped.strip(), number))

    if not lines:
        return None

    parser = _Parser(lines)
    value = parser.parse_block(0)

    if parser.peek() is not None:
        number = lines[parser.index][2]
        raise ManifestError(f"line {number}: unexpected indentation")

    return value


def _string(value, where: str) -> str:
    if not isinstance(value, str) or not value:
        raise ManifestError(f"{where}: expected a non-empty string")

    return value


def _integer(value, where: str, minimum: int, maximum: int) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise ManifestError(f"{where}: expected an integer")

    if value < minimum or value > maximum:
        raise ManifestError(f"{where}: {value} is outside {minimum}..{maximum}")

    return value


def _match(entry, where: str) -> dict:
    if not isinstance(entry, dict):
        raise ManifestError(f"{where}: expected a mapping")

    unknown = set(entry) - MATCH_KEYS

    if unknown:
        raise ManifestError(f"{where}: unknown key(s): {', '.join(sorted(unknown))}")

    if "modalias" in entry:
        if len(entry) != 1:
            raise ManifestError(f"{where}: modalias cannot be combined with other keys")

        modalias = _string(entry["modalias"], f"{where}.modalias")

        if not MODALIAS_PATTERN.fullmatch(modalias):
            raise ManifestError(f"{where}.modalias: invalid characters")

        return {"modalias": modalias}

    bus = entry.get("bus")

    if bus not in BUSES:
        raise ManifestError(f"{where}.bus: expected one of {', '.join(sorted(BUSES))}")

    result = {"bus": bus}

    for field in U16_FIELDS:
        if field in entry:
            result[field] = _integer(entry[field], f"{where}.{field}", 0, 0xFFFF)

    for field in U8_FIELDS:
        if field in entry:
            result[field] = _integer(entry[field], f"{where}.{field}", 0, 0xFF)

    # PCI and USB devices carry structured ids; platform devices are only
    # distinguished by the bus itself.
    if bus == "platform" and len(result) != 1:
        raise ManifestError(f"{where}: only bus is supported for {bus}")

    return result


def load_manifest(path: Path, allow_repo_root: bool = False) -> dict:
    if not path.is_file():
        raise ManifestError(f"{path}: missing")

    try:
        text = path.read_text(encoding="utf-8")
    except OSError as error:
        raise ManifestError(f"{path}: {error}") from error

    data = parse_yaml(text)

    if not isinstance(data, dict):
        raise ManifestError(f"{path}: expected a mapping")

    unknown = set(data) - MODULE_KEYS

    if unknown:
        raise ManifestError(f"{path}: unknown key(s): {', '.join(sorted(unknown))}")

    name = _string(data.get("name"), f"{path}: name")

    if not NAME_PATTERN.fullmatch(name):
        raise ManifestError(f"{path}: invalid module name '{name}'")

    if not allow_repo_root and name != path.parent.name:
        raise ManifestError(
            f"{path}: name '{name}' does not match directory '{path.parent.name}'"
        )

    load = data.get("load", f"{name}.km")

    if not isinstance(load, str) or not LOAD_PATTERN.fullmatch(load):
        raise ManifestError(f"{path}: load must be a plain file name")

    autoload = data.get("autoload", True)

    if not isinstance(autoload, bool):
        raise ManifestError(f"{path}: autoload must be true or false")

    priority = _integer(data.get("priority", 0), f"{path}: priority", -1000, 1000)

    depends = data.get("depends", [])
    if not isinstance(depends, list):
        raise ManifestError(f"{path}: depends must be a list")

    dependencies = []

    for index, value in enumerate(depends):
        dependency = _string(value, f"{path}: depends[{index}]")

        if not NAME_PATTERN.fullmatch(dependency):
            raise ManifestError(f"{path}: invalid dependency '{dependency}'")

        if dependency == name:
            raise ManifestError(f"{path}: a module cannot depend on itself")

        if dependency in dependencies:
            raise ManifestError(f"{path}: duplicate dependency '{dependency}'")

        dependencies.append(dependency)

    raw_provides = data.get("provides", [])
    if not isinstance(raw_provides, list):
        raise ManifestError(f"{path}: provides must be a list")

    provides = []

    for index, value in enumerate(raw_provides):
        capability = _string(value, f"{path}: provides[{index}]")

        if not CAPABILITY_PATTERN.fullmatch(capability):
            raise ManifestError(f"{path}: invalid capability '{capability}'")

        if capability in provides:
            raise ManifestError(f"{path}: duplicate capability '{capability}'")

        provides.append(capability)

    raw_matches = data.get("match", [])
    if not isinstance(raw_matches, list):
        raise ManifestError(f"{path}: match must be a list")

    matches = []

    for index, entry in enumerate(raw_matches):
        normalized = _match(entry, f"{path}: match[{index}]")

        if normalized in matches:
            raise ManifestError(f"{path}: duplicate match entry {index}")

        matches.append(normalized)

    if autoload and not matches:
        raise ManifestError(f"{path}: autoload modules need at least one match entry")

    return {
        "name": name,
        "load": load,
        "autoload": autoload,
        "priority": priority,
        "depends": dependencies,
        "provides": provides,
        "matches": matches,
    }


def _match_key(entry: dict) -> tuple:
    return tuple(sorted(entry.items()))


def load_modules(directory: Path) -> list:
    manifests = []
    root_manifest = directory / MANIFEST_NAME
    if root_manifest.is_file():
        manifests.append((root_manifest, True))
    manifests.extend(
        (path, False)
        for path in sorted(directory.glob(f"*/{MANIFEST_NAME}"))
    )
    modules = [load_manifest(path, allow_repo_root=is_root)
               for path, is_root in manifests]
    owners = {}

    for module in modules:
        for entry in module["matches"]:
            key = _match_key(entry)
            previous = owners.get(key)

            if previous is not None and previous["priority"] == module["priority"]:
                raise ManifestError(
                    f"{module['name']}: match conflicts with '{previous['name']}' "
                    f"at priority {module['priority']}"
                )

            if previous is None or module["priority"] > previous["priority"]:
                owners[key] = module

    return modules


def _number(value: int, width: int) -> str:
    return f"0x{value:0{width}x}"


def render_index(modules: list) -> str:
    lines = [INDEX_VERSION]

    for module in modules:
        lines.append(
            "module "
            f"name={module['name']} "
            f"load={module['load']} "
            f"autoload={1 if module['autoload'] else 0} "
            f"priority={module['priority']} "
            f"depends={','.join(module['depends'])} "
            f"provides={','.join(module['provides'])}"
        )

        for entry in module["matches"]:
            fields = [f"match name={module['name']}"]

            for key, value in entry.items():
                if key == "bus" or key == "modalias":
                    fields.append(f"{key}={value}")
                elif key in U16_FIELDS:
                    fields.append(f"{key}={_number(value, 4)}")
                else:
                    fields.append(f"{key}={_number(value, 2)}")

            lines.append(" ".join(fields))

    return "\n".join(lines) + "\n"


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--modules", type=Path, action="append", required=True,
                        help="directory holding a module.yaml or "
                             "<module>/module.yaml trees (repeatable)")
    parser.add_argument("--output", type=Path,
                        help="write the generated index here")
    parser.add_argument("--check", action="store_true",
                        help="validate only; do not write an index")

    arguments = parser.parse_args(argv)

    try:
        modules = []
        for directory in arguments.modules:
            modules.extend(load_modules(directory))
    except ManifestError as error:
        print(f"devd manifest: {error}", file=sys.stderr)

        return 1

    if arguments.check:
        print(f"devd manifest: {len(modules)} module(s) valid")

        return 0

    if arguments.output is None:
        parser.error("--output is required unless --check is given")

    index = render_index(modules)

    arguments.output.parent.mkdir(parents=True, exist_ok=True)
    arguments.output.write_text(index, encoding="utf-8")

    print(f"devd manifest: {len(modules)} module(s) -> {arguments.output}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
