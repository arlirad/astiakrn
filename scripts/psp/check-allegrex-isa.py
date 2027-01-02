#!/usr/bin/env python3
"""Fail if a little-endian MIPS ELF has instructions Allegrex decodes differently.

Allegrex (the PSP CPU) is MIPS II plus some MIPS32 and its own instructions.
Several MIPS32 encodings mean something else on it, or halt it. jpcsp follows
the hardware here: SPECIAL2 `mul`/`madd`/`clz`/`clo` become MTIC or HALT, and
`ldc1`/`sdc1` decode as VFPU loads and stores. An image built with the wrong
-march boots and then misbehaves far from the cause, so this runs on every
PSP kernel and user binary.

Checks raw encodings in executable sections. Data embedded in .text (jump
tables, literal pools) could produce false positives; the MIPS back end
doesn't put any there for o32 -mno-abicalls.

The cache op whitelist is what the PSP firmware uses, as jpcsp decodes it
(Decoder.java table_11): 0x01/0x03 are the two halves of the firmware's
icache invalidate-all loop, 0x04-0x0B the icache index/hit/fill ops,
0x14-0x1F the dcache ones. The remaining encodings decode to jpcsp's generic
ICACHE/DCACHE stubs and do nothing there; nothing known uses them.
"""

import struct
import sys

SHF_EXECINSTR = 0x4

ALLEGREX_CACHE_OPS = {0x01, 0x03} | set(range(0x04, 0x0C)) | set(range(0x14, 0x20))


def check_word(w: int):
    op = w >> 26
    rs = (w >> 21) & 0x1F
    rt = (w >> 16) & 0x1F
    funct = w & 0x3F

    if op == 0x00:  # SPECIAL
        if funct == 0x01:
            return "movf/movt (MIPS IV)"
        if 0x30 <= funct <= 0x36:
            return "conditional trap (teq/tne/tge/...)"
    elif op == 0x01:  # REGIMM
        if 0x08 <= rt <= 0x0E:
            return "conditional trap immediate"
    elif op == 0x10:  # COP0
        if rs in (0x00, 0x04) and (w & 0x7) != 0:
            return "mfc0/mtc0 with sel != 0 (Allegrex ignores sel)"
        if rs == 0x0B:
            return "di/ei (MIPS32r2)"
        if w in (0x42000001, 0x42000002, 0x42000006, 0x42000008):
            return "TLB instruction (the PSP has no TLB)"
        if w == 0x42000020:
            return "wait (use the Allegrex halt, 0x70000000)"
    elif op == 0x1C:  # SPECIAL2: only halt, mfic and mtic exist on Allegrex
        if w == 0x70000000:
            return None
        if rs == 0 and (w & 0x7FF) in (0x24, 0x26):
            return None
        return "MIPS32 SPECIAL2 (mul/madd/msub/clz/clo)"
    elif op == 0x1F:  # SPECIAL3: Allegrex has ext, ins and the bshfl group
        if funct not in (0x00, 0x04, 0x20):
            return "SPECIAL3 outside ext/ins/seb/seh/wsbh/bitrev (rdhwr?)"
    elif op in (0x35, 0x3D):
        return "ldc1/sdc1 (Allegrex decodes these as VFPU lv/sv)"
    elif op == 0x2F:  # cache
        if rt not in ALLEGREX_CACHE_OPS:
            return f"cache op {rt:#04x} is not an Allegrex operation"
    elif op == 0x11 and rs == 0x03:
        return "mfhc1 (MIPS32r2)"
    return None


def scan(path: str) -> int:
    blob = open(path, "rb").read()
    if blob[:4] != b"\x7fELF" or blob[4] != 1 or blob[5] != 1:
        print(f"{path}: not an ELF32 little-endian file", file=sys.stderr)
        return 2
    e_shoff, = struct.unpack_from("<I", blob, 0x20)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", blob, 0x2E)

    def section(i):
        return struct.unpack_from("<IIIIIIIIII", blob, e_shoff + i * e_shentsize)

    strtab_off = section(e_shstrndx)[4]

    def name(off):
        end = blob.index(b"\0", strtab_off + off)
        return blob[strtab_off + off:end].decode()

    problems = 0
    for i in range(e_shnum):
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size = section(i)[:6]
        if sh_type != 1 or not (sh_flags & SHF_EXECINSTR):
            continue
        for pos in range(0, sh_size - sh_size % 4, 4):
            w, = struct.unpack_from("<I", blob, sh_offset + pos)
            why = check_word(w)
            if why:
                problems += 1
                if problems <= 50:
                    print(f"{path}: {name(sh_name)}+{pos:#x} ({sh_addr + pos:#010x}): "
                          f"{w:08x}: {why}")
    if problems > 50:
        print(f"{path}: ... {problems - 50} more")
    return 1 if problems else 0


def main():
    if len(sys.argv) < 2:
        sys.exit(f"usage: {sys.argv[0]} ELF...")
    status = 0
    for path in sys.argv[1:]:
        status = max(status, scan(path))
    sys.exit(status)


if __name__ == "__main__":
    main()
