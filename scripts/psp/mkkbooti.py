#!/usr/bin/env python3
"""Pack a little-endian MIPS ELF into PSP IPL blocks (kbooti.bin / ms.ipl).

Each 4 KiB block is a KIRK CMD1 envelope. Its payload decrypts to
    u32 addr, u32 length, u32 entry, u32 checksum, data[length]
The loader copies data to addr and stops after the first block whose entry
is nonzero, so only the last block carries the entry point. Blocks must be
address-contiguous.

jpcsp's loader is reboot.java loadKbooti(). It reads at most 1024 blocks, and
it only logs a bad CMAC, but real hardware rejects one, so the CMACs here are
computed properly.

The checksum word is the 32-bit sum of the previous block's data words (0 for
the first block). That follows the pre-IPL as documented by the uofw project.
jpcsp ignores it, and it hasn't been checked on hardware.

Crypto goes through the openssl CLI so the script has no Python dependencies.
"""

import argparse
import struct
import subprocess
import sys

BLOCK_SIZE = 0x1000
CMD1_HEADER = 0x90
BLOCK_HEADER = 0x10
MAX_DATA = BLOCK_SIZE - CMD1_HEADER - BLOCK_HEADER  # 0xF60
MAX_BLOCKS = 1024
KIRK_MODE_CMD1 = 1

# The public KIRK command 1 key; jpcsp has the same bytes in crypto/KIRK.java.
KIRK1_KEY = bytes.fromhex("98c940975c1d10e87fe60ea3fd03a8ba")

# Per-image keys. Any value works; fixed so the output is reproducible.
AES_KEY = bytes.fromhex("61737469612d7073702d6165732d6b31")
CMAC_KEY = bytes.fromhex("61737469612d7073702d636d61632d31")


def openssl_cbc(key: bytes, data: bytes) -> bytes:
    assert len(data) % 16 == 0
    return subprocess.run(
        ["openssl", "enc", "-aes-128-cbc", "-nopad", "-K", key.hex(), "-iv", "00" * 16],
        input=data, capture_output=True, check=True).stdout


def openssl_cmac(key: bytes, data: bytes) -> bytes:
    out = subprocess.run(
        ["openssl", "mac", "-cipher", "AES-128-CBC", "-macopt", "hexkey:" + key.hex(), "-binary", "CMAC"],
        input=data, capture_output=True, check=True).stdout
    assert len(out) == 16
    return out


def load_elf(path: str):
    """Return (entry, base, flat image) from the PT_LOAD file contents."""
    blob = open(path, "rb").read()
    if blob[:4] != b"\x7fELF":
        sys.exit(f"{path}: not an ELF file")
    if blob[4] != 1 or blob[5] != 1:
        sys.exit(f"{path}: need ELF32 little-endian, got class {blob[4]} data {blob[5]}")
    (e_type, e_machine, _, e_entry, e_phoff, _, _, _, e_phentsize, e_phnum) = struct.unpack_from(
        "<HHIIIIIHHH", blob, 16)
    if e_machine != 8:
        sys.exit(f"{path}: e_machine {e_machine} is not MIPS")

    segments = []
    for i in range(e_phnum):
        p_type, p_offset, p_vaddr, _, p_filesz, p_memsz, _, _ = struct.unpack_from(
            "<IIIIIIII", blob, e_phoff + i * e_phentsize)
        if p_type == 1 and p_filesz:
            segments.append((p_vaddr, blob[p_offset:p_offset + p_filesz]))
    if not segments:
        sys.exit(f"{path}: no loadable segments")

    segments.sort()
    base = segments[0][0]
    end = max(vaddr + len(data) for vaddr, data in segments)
    image = bytearray(end - base)
    for vaddr, data in segments:
        image[vaddr - base:vaddr - base + len(data)] = data
    return e_entry, base, bytes(image)


def pack_block(addr: int, data: bytes, entry: int, checksum: int, enc_keys: bytes) -> bytes:
    payload = struct.pack("<IIII", addr, len(data), entry, checksum) + data
    data_size = len(payload)
    padded = payload + b"\0" * (-len(payload) % 16)
    encrypted = openssl_cbc(AES_KEY, padded)

    header = bytearray(CMD1_HEADER)
    header[0x00:0x20] = enc_keys
    struct.pack_into("<I", header, 0x60, KIRK_MODE_CMD1)
    struct.pack_into("<II", header, 0x70, data_size, 0)  # size, data offset

    signed = bytes(header[0x60:]) + encrypted
    header[0x20:0x30] = openssl_cmac(CMAC_KEY, signed[:0x30])
    header[0x30:0x40] = openssl_cmac(CMAC_KEY, signed)

    block = bytes(header) + encrypted
    return block + b"\0" * (BLOCK_SIZE - len(block))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("elf")
    ap.add_argument("output")
    ap.add_argument("--entry", type=lambda s: int(s, 0), help="override the ELF entry point")
    args = ap.parse_args()

    entry, base, image = load_elf(args.elf)
    if args.entry is not None:
        entry = args.entry
    if entry == 0:
        sys.exit("entry point is 0, and the loader treats 0 as 'more blocks follow'")

    chunks = [image[i:i + MAX_DATA] for i in range(0, len(image), MAX_DATA)]
    # jpcsp ignores a kbooti.bin of one block or less.
    if len(chunks) == 1:
        half = (len(image) // 2 + 3) & ~3
        chunks = [image[:half], image[half:]]
    if len(chunks) > MAX_BLOCKS:
        sys.exit(f"image is {len(image):#x} bytes, {len(chunks)} blocks; the loader reads at most "
                 f"{MAX_BLOCKS} ({MAX_BLOCKS * MAX_DATA:#x} bytes)")

    enc_keys = openssl_cbc(KIRK1_KEY, AES_KEY + CMAC_KEY)
    out = bytearray()
    addr = base
    checksum = 0
    for index, chunk in enumerate(chunks):
        last = index == len(chunks) - 1
        out += pack_block(addr, chunk, entry if last else 0, checksum, enc_keys)
        padded = chunk + b"\0" * (-len(chunk) % 4)
        checksum = sum(struct.unpack(f"<{len(padded) // 4}I", padded)) & 0xFFFFFFFF
        addr += len(chunk)

    with open(args.output, "wb") as f:
        f.write(out)
    print(f"{args.output}: {len(chunks)} blocks, {base:#010x}-{base + len(image):#010x}, entry {entry:#010x}")


if __name__ == "__main__":
    main()
