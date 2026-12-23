#!/ usr / bin / env python3
import struct
import sys


MAGIC = 0x41535453
VERSION = 1
HEADER_SIZE = 20
ENTRY_SIZE = 16
# The reservation floor and the granularity of a recorded budget.  The
# generator only ever grows the budget, so several images sharing one build
# directory (the kernel and its test images have different symbol counts)
# cannot make it oscillate.
BUDGET_FLOOR = 1048576
BUDGET_QUANTUM = 65536
STB_LOCAL = 0
STB_GLOBAL = 1
STB_WEAK = 2
STV_DEFAULT = 0
STV_HIDDEN = 2
SHT_SYMTAB = 2
SHT_STRTAB = 3

#Compiler runtime helpers the linker localizes in the final image.Modules
#call 64 - bit arithmetic helpers(__umoddi3 on ILP32, ...) and must resolve
#them against the kernel that already contains them.
RUNTIME_HELPERS = {
    b"__udivdi3", b"__umoddi3", b"__divdi3", b"__moddi3", b"__udivmoddi4",
    b"__muldi3", b"__ashldi3", b"__ashrdi3", b"__lshrdi3",
}


def fail(message):
    raise SystemExit(message)


def budget_size(needed):
    """Next reservation for a table of `needed` bytes: 25% headroom, rounded
    up to a quantum, never below the floor."""
    size = (needed * 5 // 4 + BUDGET_QUANTUM - 1) // BUDGET_QUANTUM * BUDGET_QUANTUM

    return max(BUDGET_FLOOR, size)


def record_budget(path, needed):
    """Grow the linker reservation recorded in `path`, if 25% headroom over
    `needed` is larger than what is already there.  Never shrinks: one build
    directory links several images with different symbol counts, and a
    shrinking budget would make them fight over it."""
    if path is None:
        return

    size = budget_size(needed)
    current = 0
    try:
        with open(path) as stream:
            for line in stream:
                if line.startswith("__kernel_symbols_bytes"):
                    current = int(line.split("=", 1)[1].strip().rstrip(";"))
    except (OSError, ValueError, IndexError):
        current = 0

    if size <= current:
        return

    with open(path, "w") as stream:
        stream.write("__kernel_symbols_bytes = {};\n".format(size))


def section_headers(data, header, elf_class, order):
    _, _, _, _, _, _, shoff, _, _, _, _, shentsize, shnum, shstrndx = header
    expected = 40 if elf_class == 32 else 64
    fmt = order + ("IIIIIIIIII" if elf_class == 32 else "IIQQQQIIQQ")
    if shentsize != expected or shnum == 0 or shstrndx >= shnum:
        fail("invalid section header table")
    end = shoff + shentsize * shnum
    if end > len(data):
        fail("truncated section header table")
    return [struct.unpack_from(fmt, data, shoff + i * shentsize)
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


def symbols(data, sections, elf_class, order):
    for index, section in enumerate(sections):
        if section[1] != SHT_SYMTAB:
            continue
        off, size, entsize, link = section[4], section[5], section[9], section[6]
        expected = 16 if elf_class == 32 else 24
        if entsize != expected or size % entsize != 0 or link >= len(sections):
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
            if elf_class == 32:
                name, value, _, info, other, shndx = struct.unpack_from(
                    order + "IIIBBH", data, cursor)
            else:
                name, info, other, shndx, value, _ = struct.unpack_from(
                    order + "IBBHQQ", data, cursor)
            binding = info >> 4
            visibility = other & 0x3
            if name >= len(raw):
                fail("symbol name offset is out of bounds")
            end = raw.find(b"\0", name)
            if end < 0:
                fail("unterminated symbol name")
            symbol = raw[name:end]
            if shndx == 0 or end == name:
                continue
            if binding == STB_LOCAL:
                # libgcc marks the ARM EABI runtime helpers hidden, which the
                # linker turns into local hidden symbols; modules still call
                # them by name (32-bit ARM synthesises __aeabi_* calls).  The
                # same happens to the generic libgcc helpers on other 32-bit
                # targets (i386 localises __udivdi3, ...).
                if visibility not in (STV_DEFAULT, STV_HIDDEN) or not (
                        symbol.startswith(b"__aeabi_") or
                        symbol in RUNTIME_HELPERS):
                    continue
            elif binding not in (STB_GLOBAL, STB_WEAK) or visibility != STV_DEFAULT:
                if symbol not in RUNTIME_HELPERS:
                    continue
            select_symbol(found, symbol, binding, value)
        return sorted((symbol, value) for symbol, (_, value) in found.items())
    fail("kernel symtab is missing")


def main():
    if len(sys.argv) not in (2, 3):
        fail("usage: generate_module_symbols.py kernel.elf [size-fragment.ld]")
    path = sys.argv[1]
    # Optional linker-script fragment that records the measured reservation.
    budget_path = sys.argv[2] if len(sys.argv) == 3 else None
    with open(path, "rb") as stream:
        data = bytearray(stream.read())
    if len(data) < 52 or data[:4] != b"\x7fELF" or data[5] not in (1, 2):
        fail("not an ELF image")
    # The kernel may be big-endian (ppc); the ELF structures follow EI_DATA.
    order = ">" if data[5] == 2 else "<"
    if data[4] == 1:
        elf_class = 32
        header = struct.unpack_from(order + "16sHHIIIIIHHHHHH", data, 0)
    elif data[4] == 2:
        elf_class = 64
        if len(data) < 64:
            fail("truncated ELF header")
        header = struct.unpack_from(order + "16sHHIQQQIHHHHHH", data, 0)
    else:
        fail("unsupported ELF class")
    sections, shstrndx = section_headers(data, header, elf_class, order)
    table_index = next((i for i in range(len(sections))
                        if section_name(data, sections, shstrndx, i) == ".kernel_symbols"),
                       None)
    if table_index is None:
        fail(".kernel_symbols section is missing")
    table = sections[table_index]
    section_offset, section_size = table[4], table[5]
    if section_offset + section_size > len(data):
        fail("truncated .kernel_symbols section")

    entries = symbols(data, sections, elf_class, order)
    names = bytearray()
    encoded_entries = bytearray()
    for name, address in entries:
        name_offset = len(names)
        names.extend(name)
        names.append(0)
        # The module ABI table is little-endian by definition: the kernel
        # reader (src/mod/exports.cpp) assembles each field LE regardless of
        # the kernel's own byte order.
        encoded_entries.extend(struct.pack("<QI", address, name_offset))
        encoded_entries.extend(b"\0\0\0\0")
    strings_offset = HEADER_SIZE + len(encoded_entries)
    total_size = strings_offset + len(names)
    if total_size > section_size:
        record_budget(budget_path, total_size)
        if budget_path is not None:
            fail(".kernel_symbols section is too small: the image has {} "
                 "exported symbols needing {} bytes, the linker script "
                 "reserves {}.  The measured reservation ({}) has been "
                 "recorded; re-run the build.".format(
                     len(entries), total_size, section_size,
                     budget_size(total_size)))
        fail(".kernel_symbols section is too small: the image has {} exported "
             "symbols needing {} bytes, the linker script reserves {}. Grow "
             "the reservation in the port linker script.".format(
                 len(entries), total_size, section_size))
    record_budget(budget_path, total_size)
    print(".kernel_symbols: {} symbols, {} of {} bytes ({}%)".format(
        len(entries), total_size, section_size, (total_size * 100) // section_size))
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
