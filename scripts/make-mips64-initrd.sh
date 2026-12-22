#!/usr/bin/env bash
# Build the minimal MIPS64 bring-up initrd.
#
#   make-mips64-initrd.sh <output.cpio>
#
# The archive is a newc/cpio image carrying a freestanding /sbin/init (by
# default the yielding stub src/boot/malta/arch/mips64/fixtures/init_stub.S; set
# ASTIA_INIT_SOURCE to use another fixture, e.g. fault_init.S), plus the /dev
# and /tmp mount points the kernel expects.  The init ELF is linked at the port's user
# image base, read from include/arch/mips64/astia/arch/user_layout.hpp.
#
# Boot it with:
#   qemu-system-mips64 -M malta -cpu Loongson-3A4000 -m 256M \
#       -display none -monitor none \
#       -serial null -serial null -serial stdio \
#       -initrd <output.cpio> -kernel <build>/src/astiakrn
set -Eeuo pipefail

if [[ $# -ne 1 ]]; then
    printf 'usage: %s <output.cpio>\n' "$0" >&2
    exit 2
fi

output="$1"
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
stub="${ASTIA_INIT_SOURCE:-${root}/src/boot/malta/arch/mips64/fixtures/init_stub.S}"
layout="${root}/include/arch/mips64/astia/arch/user_layout.hpp"
cc="${CC:-clang}"
march="${MARCH:-mips64r2}"
mabi="${MABI:-64}"

[[ -f "$stub" ]] || { printf 'missing stub: %s\n' "$stub" >&2; exit 1; }
[[ -f "$layout" ]] || { printf 'missing layout: %s\n' "$layout" >&2; exit 1; }

base="$(grep -o 'image_base *= *0x[0-9a-fA-F]*' "$layout" | head -n 1 |
    grep -o '0x[0-9a-fA-F]*')"
[[ -n "$base" ]] || { printf 'cannot read image_base from %s\n' "$layout" >&2; exit 1; }

work="$(dirname -- "$output")/.mips64-initrd.$$"
mkdir -p "$work"
trap 'rm -rf -- "$work"' EXIT

cat >"$work/init.ld" <<EOF
ENTRY(_start)
/* FILEHDR PHDRS keeps the ELF header and program headers inside the first
   PT_LOAD, so the kernel can publish a valid AT_PHDR. */
PHDRS
{
    text PT_LOAD FILEHDR PHDRS FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data PT_LOAD FLAGS(6);
}
SECTIONS
{
    /* Leave the ELF header and program headers at the image base, inside the
       first PT_LOAD, so AT_PHDR is valid. */
    . = ${base} + SIZEOF_HEADERS;
    .text : { *(.text .text.*) } :text
    . = ALIGN(4096);
    .rodata : { *(.rodata .rodata.*) } :rodata
    . = ALIGN(4096);
    .data : { *(.data .data.*) } :data
    . = ALIGN(4096);
    .bss : { *(.bss .bss.*) *(COMMON) } :data
}
EOF

"$cc" --target=mips64-linux-gnuabi64 \
    "-march=${march}" "-mabi=${mabi}" \
    -mbig-endian -mno-abicalls -mno-gpopt -msoft-float \
    -ffreestanding -fno-builtin -fno-stack-protector -O1 \
    -I"${root}/include" -I"${root}/include/arch/mips64" \
    -nostdlib -static -Wl,--no-dynamic-linker -Wl,-z,max-page-size=4096 \
    -fuse-ld=lld -T "$work/init.ld" \
    "$stub" -o "$work/init.elf"

python3 - "$work/init.elf" "$output" <<'PY'
import pathlib
import sys

init = pathlib.Path(sys.argv[1]).read_bytes()
output = pathlib.Path(sys.argv[2])


def entry(name, data, mode, ino):
    namez = name.encode() + b'\0'
    fields = [ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(namez), 0]
    header = b'070701' + b''.join(b'%08x' % field for field in fields)
    return (header + namez + b'\0' * ((-(110 + len(namez))) % 4) + data +
            b'\0' * ((-len(data)) % 4))


archive = b''
for index, (name, mode) in enumerate(
        [('sbin', 0o040755), ('dev', 0o040755), ('tmp', 0o040777)]):
    archive += entry(name, b'', mode, index + 1)
archive += entry('sbin/init', init, 0o100755, 10)
archive += entry('TRAILER!!!', b'', 0, 0)

output.write_bytes(archive)
print('wrote %s (%d bytes)' % (output, len(archive)))
PY
