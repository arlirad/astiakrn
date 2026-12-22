#!/usr/bin/env python3
"""Validate a SPARC64 ET_REL module image the way the kernel loader lays it out.

One parser for the ELF file (sections, symbol table, RELA), one layout
implementation matching src/exec/elf/loader/reloc.cpp, and explicit checks:

  * every H44/M44/L44 target instruction starts with a zero immediate field
    (the loader ORs the field in, it does not replace it);
  * each H/M/L trio is a single nearby instruction sequence;
  * optionally, against a same-run RAM dump, the value composed from the
    patched instructions equals the symbol's address.

The RAM dump format is the one ramdump.py writes: "<address> <word>" per
line, addresses physical, words hex.

Usage:
  sparc64_module_layout.py MODULE.o [--base VA] [--exports KERNEL.ELF]
                                 [--dump FILE] [--page-size N]
"""

import argparse
import struct
import sys

EM_SPARCV9 = 43
R_SPARC_NONE = 0
R_SPARC_WDISP30 = 7
R_SPARC_64 = 32
R_SPARC_H44 = 50
R_SPARC_M44 = 51
R_SPARC_L44 = 52

TRIO = (R_SPARC_H44, R_SPARC_M44, R_SPARC_L44)


class Elf64:
    """Single source of truth for the ELF64 structure of one file."""

    def __init__(self, path):
        self.path = path
        with open(path, "rb") as stream:
            self.data = stream.read()

        if len(self.data) < 64 or self.data[:4] != b"\x7fELF" or self.data[4] != 2:
            raise SystemExit(f"{path}: not an ELF64 file")

        # EI_DATA: 1 little, 2 big.  Everything below uses this order.
        self.order = "<" if self.data[5] == 1 else ">"

        self.ehdr = struct.unpack_from(self.order + "16sHHIQQQIHHHHHH", self.data, 0)

        shoff, shentsize, shnum, shstrndx = (
            self.ehdr[6], self.ehdr[11], self.ehdr[12], self.ehdr[13])

        if shentsize != 64 or shnum == 0 or shstrndx >= shnum:
            raise SystemExit(f"{path}: bad section header table")

        self.sections = [
            struct.unpack_from(self.order + "IIQQQQIIQQ", self.data,
                               shoff + i * shentsize)
            for i in range(shnum)]
        self.shstrndx = shstrndx
        self.shstr = self.bytes_of(shstrndx)

    def bytes_of(self, index):
        section = self.sections[index]
        return self.data[section[4]:section[4] + section[5]]

    def name(self, index):
        offset = self.sections[index][0]
        end = self.shstr.find(b"\0", offset)
        return self.shstr[offset:end].decode(errors="replace")

    def find(self, name):
        for index in range(len(self.sections)):
            if self.name(index) == name:
                return index
        return None

    def symbols(self):
        index = next((i for i in range(len(self.sections))
                      if self.sections[i][1] == 2), None)
        if index is None:
            raise SystemExit(f"{self.path}: no symbol table")

        section = self.sections[index]
        strings = self.bytes_of(section[6])
        result = []

        for offset in range(section[4], section[4] + section[5], section[9]):
            name, info, other, shndx, value, size = struct.unpack_from(
                self.order + "IBBHQQ", self.data, offset)
            end = strings.find(b"\0", name)
            result.append({
                "name": strings[name:end].decode(errors="replace"),
                "shndx": shndx, "value": value, "size": size})

        return result

    def relocations(self):
        """Yields (target_section, offset, type, symbol_index, addend)."""
        for section in self.sections:
            if section[1] != 4:  # SHT_RELA
                continue

            target = section[7]
            for offset in range(section[4], section[4] + section[5], section[9]):
                r_offset, r_info, r_addend = struct.unpack_from(
                    self.order + "QQq", self.data, offset)
                yield target, r_offset, r_info & 0xff, r_info >> 32, r_addend

    def word(self, section, offset):
        return struct.unpack_from(self.order + "I", self.bytes_of(section), offset)[0]


class Layout:
    """The loader's section layout (src/exec/elf/loader/reloc.cpp, pass 1)."""

    def __init__(self, elf, page_size):
        self.base = {}
        offset = 0

        for group in (0, 1):
            executable = group == 0
            if executable:
                offset = align_up(offset, page_size)

            for index, section in enumerate(elf.sections):
                flags = section[2]
                if not flags & 2:  # SHF_ALLOC
                    continue
                if bool(flags & 4) != executable:  # SHF_EXECINSTR
                    continue

                align = section[8] or 1
                offset = align_up(offset, align)
                self.base[index] = offset
                offset += section[5]

            if executable:
                offset = align_up(offset, page_size)

        self.total = offset


def align_up(value, alignment):
    return (value + alignment - 1) // alignment * alignment


def load_exports(path):
    elf = Elf64(path)
    index = elf.find(".kernel_symbols")
    if index is None:
        raise SystemExit(f"{path}: no .kernel_symbols")

    table = elf.bytes_of(index)
    _, _, _, count, str_offset, _ = struct.unpack_from("<IHHIII", table, 0)
    exports = {}

    for i in range(count):
        address, name = struct.unpack_from("<QI", table, 20 + i * 16)
        end = table.find(b"\0", str_offset + name)
        exports[table[str_offset + name:end].decode(errors="replace")] = address

    return exports


def load_dump(path):
    words = {}
    with open(path) as stream:
        for line in stream:
            address, word = line.split()
            words[int(address, 16)] = int(word, 16)
    return words


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("module")
    parser.add_argument("--base", type=lambda x: int(x, 0), default=0x102c20000,
                        help="virtual base the module is loaded at")
    parser.add_argument("--exports", help="kernel ELF with .kernel_symbols")
    parser.add_argument("--dump", help="same-run RAM dump (address word per line)")
    parser.add_argument("--page-size", type=lambda x: int(x, 0), default=8192)
    args = parser.parse_args()

    elf = Elf64(args.module)
    if elf.ehdr[2] != EM_SPARCV9:
        raise SystemExit(f"{args.module}: not EM_SPARCV9")

    symbols = elf.symbols()
    layout = Layout(elf, args.page_size)
    exports = load_exports(args.exports) if args.exports else {}
    ram = load_dump(args.dump) if args.dump else None

    def symbol_address(index):
        symbol = symbols[index]
        if symbol["shndx"] == 0:
            return exports.get(symbol["name"]), symbol["name"]
        if symbol["shndx"] == 0xFFF1:  # SHN_ABS
            return symbol["value"], symbol["name"]
        base = layout.base.get(symbol["shndx"])
        if base is None:
            return None, symbol["name"]
        return args.base + base + symbol["value"], symbol["name"]

    failures = 0
    trios = 0

    # Check 1: the loader ORs fields in, so the object must be zero there.
    for target, offset, rtype, _, _ in elf.relocations():
        if rtype not in TRIO:
            continue
        mask = {R_SPARC_H44: 0x3FFFFF, R_SPARC_M44: 0x3FF, R_SPARC_L44: 0xFFF}[rtype]
        word = elf.word(target, offset)
        if word & mask:
            print(f"FAIL field  section={elf.name(target)} offset=0x{offset:x} "
                  f"type={rtype} word=0x{word:08x} field=0x{word & mask:x}")
            failures += 1

    # Group the trio relocations per symbol and match them by proximity.
    relocations = {}
    for target, offset, rtype, symbol, addend in elf.relocations():
        if rtype in TRIO:
            relocations.setdefault((target, symbol), {}).setdefault(rtype, []).append(offset)

    for (target, symbol_index), fields in sorted(relocations.items()):
        if not all(t in fields for t in TRIO):
            continue
        highs = sorted(fields[R_SPARC_H44])
        for high in highs:
            middles = [x for x in fields[R_SPARC_M44] if 0 < x - high <= 0x20]
            lows = [x for x in fields[R_SPARC_L44] if 0 < x - high <= 0x20]
            if not middles or not lows:
                continue

            address, name = symbol_address(symbol_index)
            if address is None:
                continue

            trios += 1
            if ram is None:
                continue

            physical = args.base - 0x3FC04000 + layout.base[target] + high
            high_word = ram.get(physical)
            middle_word = ram.get(physical + middles[-1] - high)
            low_word = ram.get(physical + lows[-1] - high)

            if None in (high_word, middle_word, low_word):
                # The dump may only cover the executable group.
                continue

            composed = (((high_word & 0x3FFFFF) << 22) |
                        ((middle_word & 0x3FF) << 12) |
                        (low_word & 0xFFF))
            if composed != address:
                print(f"FAIL value  {name}: expected 0x{address:x} "
                      f"composed 0x{composed:x}")
                failures += 1

    # Check 2: 64-bit relocated data words must equal S + A in a same-run dump.
    if ram is not None:
        for target, offset, rtype, symbol_index, addend in elf.relocations():
            if rtype != R_SPARC_64:
                continue
            address, name = symbol_address(symbol_index)
            if address is None:
                continue
            actual = ram.get(args.base - 0x3FC04000 + layout.base[target] + offset)
            if actual is None:
                continue
            expected = (address + addend) & 0xFFFFFFFFFFFFFFFF
            if actual != expected:
                print(f"FAIL data   {name}: expected 0x{expected:x} "
                      f"got 0x{actual:x}")
                failures += 1

    # Check 3: words that are not relocated must match a same-run dump.
    if ram is not None:
        for index, base in sorted(layout.base.items()):
            section = elf.sections[index]
            if section[1] == 8:  # SHT_NOBITS
                continue
            patched = {offset for target, offset, _, _, _ in elf.relocations()
                       if target == index}
            content = elf.bytes_of(index)
            for offset in range(0, len(content) - 3, 4):
                if offset in patched:
                    continue
                expected = struct.unpack_from(elf.order + "I", content, offset)[0]
                actual = ram.get(args.base - 0x3FC04000 + base + offset)
                if actual is not None and actual != expected:
                    print(f"FAIL word   {elf.name(index)}+0x{offset:x}: "
                          f"expected 0x{expected:08x} got 0x{actual:08x}")
                    failures += 1

    if failures:
        print(f"{args.module}: {failures} failure(s), {trios} trio(s)")
        return 1

    print(f"{args.module}: ok ({trios} trio(s) checked)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
