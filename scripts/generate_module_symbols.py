#!/usr/bin/env python3
"""Fill the .kernel_symbols table of a linked kernel image.

Reads the ELF symbol table (ELF32 or ELF64, either byte order) and writes the
exported global/weak symbols into the reserved .kernel_symbols section.  The
table encoding itself is little-endian regardless of the image byte order:
the in-kernel reader (src/mod/exports.cpp) decodes it byte by byte.
"""
import struct
import sys


MAGIC = 0x41535453
VERSION = 1
HEADER_SIZE = 20
ENTRY_SIZE = 16
STB_GLOBAL = 1
STB_WEAK = 2
STV_DEFAULT = 0
SHT_SYMTAB = 2
SHT_STRTAB = 3


def fail(message):
    raise SystemExit(message)


class image_format:
    def __init__(self, elf_class, little_endian):
        self.elf_class = elf_class
        self.endian = "<" if little_endian else ">"
        if elf_class == 2:
            self.header = self.endian + "16sHHIQQQIHHHHHH"
            self.header_size = 64
            self.section = self.endian + "IIQQQQIIQQ"
            self.section_size = 64
            self.symbol = self.endian + "IBBHQQ"
            self.symbol_size = 24
        else:
            self.header = self.endian + "16sHHIIIIIHHHHHH"
            self.header_size = 40
            self.section = self.endian + "IIIIIIIIII"
            self.section_size = 40
            self.symbol = self.endian + "IIIBBH"
            self.symbol_size = 16


def section_headers(data, header, fmt):
    (_, _, _, _, _, _, shoff, _, _, _, _, shentsize, shnum, shstrndx) = header
    if shentsize != fmt.section_size or shnum == 0 or shstrndx >= shnum:
        fail("invalid section header table")
    end = shoff + shentsize * shnum
    if end > len(data):
        fail("truncated section header table")
    return [struct.unpack_from(fmt.section, data, shoff + i * shentsize)
            for i in range(shnum)], shstrndx


def section_name(data, sections, shstrndx, index):
    shstr = sections[shstrndx]
    off, size = shstr[4], shstr[5]
    if off > len(data) or size > len(data) - off:
        fail("invalid section-name string table")
    name_off = sections[index][0]
    if name_off >= size:
        fail("section name offset is out of bounds")
    end = data.find(b"\0", off + name_off, off + size)
    if end < 0:
        fail("unterminated section name")
    try:
        return bytes(data[off + name_off:end]).decode("ascii")
    except UnicodeDecodeError:
        fail("section name is not ASCII")


def select_symbol(found, symbol, binding, value):
    previous = found.get(symbol)
    if previous is None:
        found[symbol] = (binding, value)
        return
    previous_binding, previous_value = previous
    if previous_binding != binding:
        if binding == STB_GLOBAL:
            found[symbol] = (binding, value)
        return
    if previous_value != value:
        fail("conflicting addresses for symbol " + repr(symbol))


def symbols(data, sections, fmt):
    for index, section in enumerate(sections):
        if section[1] != SHT_SYMTAB:
            continue
        off, size, entsize, link = section[4], section[5], section[9], section[6]
        if entsize != fmt.symbol_size or size % entsize != 0 or link >= len(sections):
            fail("invalid kernel symtab")
        if off > len(data) or size > len(data) - off:
            fail("truncated kernel symtab")
        strings = sections[link]
        if strings[1] != SHT_STRTAB or strings[4] > len(data) or \
                strings[5] > len(data) - strings[4]:
            fail("invalid kernel strtab")
        raw = bytes(data[strings[4]:strings[4] + strings[5]])
        found = {}
        for cursor in range(off, off + size, entsize):
            fields = struct.unpack_from(fmt.symbol, data, cursor)
            if fmt.elf_class == 2:
                name, info, other, shndx, value = \
                    fields[0], fields[1], fields[2], fields[3], fields[4]
            else:
                name, value, info, other, shndx = \
                    fields[0], fields[1], fields[3], fields[4], fields[5]
            binding = info >> 4
            visibility = other & 0x3
            if name >= len(raw):
                fail("symbol name offset is out of bounds")
            end = raw.find(b"\0", name)
            if end < 0:
                fail("unterminated symbol name")
            if (binding not in (STB_GLOBAL, STB_WEAK) or
                    visibility != STV_DEFAULT or shndx == 0):
                continue
            if end == name:
                continue
            symbol = raw[name:end]
            select_symbol(found, symbol, binding, value)
        return sorted((symbol, value) for symbol, (_, value) in found.items())
    fail("kernel symtab is missing")


def main():
    if len(sys.argv) != 2:
        fail("usage: generate_module_symbols.py kernel.elf")
    path = sys.argv[1]
    with open(path, "rb") as stream:
        data = bytearray(stream.read())
    if len(data) < 16 or data[:4] != b"\x7fELF" or data[4] not in (1, 2) or \
            data[5] not in (1, 2):
        fail("not an ELF image")
    fmt = image_format(data[4], data[5] == 1)
    header = struct.unpack_from(fmt.header, data, 0)
    sections, shstrndx = section_headers(data, header, fmt)
    table_index = next((i for i in range(len(sections))
                        if section_name(data, sections, shstrndx, i) == ".kernel_symbols"),
                       None)
    if table_index is None:
        fail(".kernel_symbols section is missing")
    table = sections[table_index]
    section_offset, section_size = table[4], table[5]
    if section_offset + section_size > len(data):
        fail("truncated .kernel_symbols section")

    entries = symbols(data, sections, fmt)
    names = bytearray()
    encoded_entries = bytearray()
    for name, address in entries:
        name_offset = len(names)
        names.extend(name)
        names.append(0)
        encoded_entries.extend(struct.pack("<QI", address, name_offset))
        encoded_entries.extend(b"\0\0\0\0")
    strings_offset = HEADER_SIZE + len(encoded_entries)
    total_size = strings_offset + len(names)
    if total_size > section_size:
        fail(".kernel_symbols section is too small: the image has {} exported "
             "symbols needing {} bytes, the linker reserves {}. Grow the "
             "reservation in the port linker script.".format(
                 len(entries), total_size, section_size))
    if total_size * 100 >= section_size * 85:
        print("warning: .kernel_symbols is {}% full ({} of {} bytes, {} "
              "symbols); grow the reservation in the port linker script "
              "before it overflows".format(
                  (total_size * 100) // section_size, total_size,
                  section_size, len(entries)), file=sys.stderr)
    encoded = bytearray(section_size)
    struct.pack_into("<IHHIII", encoded, 0, MAGIC, VERSION, ENTRY_SIZE,
                     len(entries), strings_offset, total_size)
    encoded[HEADER_SIZE:HEADER_SIZE + len(encoded_entries)] = encoded_entries
    encoded[strings_offset:total_size] = names
    data[section_offset:section_offset + section_size] = encoded
    with open(path, "wb") as stream:
        stream.write(data)


if __name__ == "__main__":
    main()
