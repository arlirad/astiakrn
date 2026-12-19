#!/usr/bin/env python3
"""Write a deliberately malformed copy of an ELF image for the loader tests.

usage: make_malformed_elf.py <source.elf> <output> <case>

cases:
  bad-phoff          e_phoff points past the file
  bad-phnum          e_phnum far beyond the section table
  filesz-gt-memsz    a PT_LOAD has p_filesz > p_memsz
  segment-beyond     a PT_LOAD extends past the end of the file
  bad-interp         PT_INTERP names a path that does not exist
  entry-outside      e_entry is not inside any PT_LOAD

Every case must be rejected by the loader with a clean error (ENOEXEC or a
named diagnostic), never crash, hang or fault the kernel.
"""
import struct
import sys


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2

    source, output, case = sys.argv[1], sys.argv[2], sys.argv[3]

    with open(source, "rb") as stream:
        image = bytearray(stream.read())

    if image[0:4] != b"\x7fELF":
        print(f"{source}: not an ELF image", file=sys.stderr)
        return 1

    little = image[5] == 1
    order = "<" if little else ">"
    is64 = image[4] == 2

    if is64:
        e_phoff = struct.unpack_from(order + "Q", image, 32)[0]
        e_phentsize = struct.unpack_from(order + "H", image, 54)[0]
        e_phnum = struct.unpack_from(order + "H", image, 56)[0]

        def phdr(index):
            at = e_phoff + index * e_phentsize
            return at, struct.unpack_from(order + "IIQQQQQQ", image, at)

        def write_phdr(at, fields):
            struct.pack_into(order + "IIQQQQQQ", image, at, *fields)
    else:
        e_phoff = struct.unpack_from(order + "I", image, 28)[0]
        e_phentsize = struct.unpack_from(order + "H", image, 42)[0]
        e_phnum = struct.unpack_from(order + "H", image, 44)[0]

        def phdr(index):
            at = e_phoff + index * e_phentsize
            return at, struct.unpack_from(order + "IIIIIIII", image, at)

        def write_phdr(at, fields):
            struct.pack_into(order + "IIIIIIII", image, at, *fields)

    if case == "bad-phoff":
        struct.pack_into(order + ("Q" if is64 else "I"), image,
                         32 if is64 else 28, len(image) + 0x10000)
    elif case == "bad-phnum":
        struct.pack_into(order + "H", image, 56 if is64 else 44, 0xFFFF)
    elif case in ("filesz-gt-memsz", "segment-beyond"):
        patched = False
        for index in range(e_phnum):
            at, fields = phdr(index)
            p_type = fields[0]
            if p_type != 1:  # PT_LOAD
                continue
            if is64:
                p_offset, p_vaddr, p_paddr, p_filesz, p_memsz = fields[2:7]
                if case == "filesz-gt-memsz":
                    fields = fields[:5] + (p_memsz + 0x2000,) + fields[6:]
                else:
                    fields = fields[:2] + (p_offset, p_vaddr, p_paddr,
                                          len(image) + 0x10000,
                                          max(p_memsz, len(image) + 0x10000)) + fields[7:]
            else:
                p_offset, p_vaddr, p_paddr, p_filesz, p_memsz = fields[1:6]
                if case == "filesz-gt-memsz":
                    fields = fields[:4] + (p_memsz + 0x2000,) + fields[5:]
                else:
                    fields = fields[:1] + (p_offset, p_vaddr, p_paddr,
                                           len(image) + 0x10000,
                                           max(p_memsz, len(image) + 0x10000)) + fields[6:]
            write_phdr(at, fields)
            patched = True
            break
        if not patched:
            print(f"{source}: no PT_LOAD", file=sys.stderr)
            return 1
    elif case == "bad-interp":
        patched = False
        for index in range(e_phnum):
            at, fields = phdr(index)
            if fields[0] != 3:  # PT_INTERP
                continue
            offset = fields[2] if is64 else fields[1]
            length = fields[5] if is64 else fields[4]
            text = b"/nonexistent-interp.so\x00"
            text = text[:length].ljust(length, b"\x00")
            image[offset:offset + length] = text
            patched = True
            break
        if not patched:
            print(f"{source}: no PT_INTERP", file=sys.stderr)
            return 1
    elif case == "entry-outside":
        # 0x1000 is below the fixture's first PT_LOAD vaddr.
        struct.pack_into(order + ("Q" if is64 else "I"), image, 24, 0x1000)
    else:
        print(f"unknown case: {case}", file=sys.stderr)
        return 2

    with open(output, "wb") as stream:
        stream.write(image)

    return 0


if __name__ == "__main__":
    sys.exit(main())
