#!/usr/bin/env bash
# Build the minimal SPARC64 bring-up initrd.
#
#   make-sparc64-initrd.sh <output.cpio>
#
# The archive is a newc/cpio image carrying a freestanding /sbin/init
# (src/boot/sparc64-sun4u/fixtures/init_stub.S) plus the mount-point
# directories the kernel expects.  The init ELF is linked at the port's user
# image base, read from include/astia/arch/sparc64/user_layout.hpp.
#
# Environment: CC (default clang), LD (default sparc64-linux-gnu-ld; LLD has
# no SPARC backend, so the GNU binutils linker is used).  Boot it with:
#   qemu-system-sparc64 -M sun4u -m 128M -nographic \
#       -initrd <output.cpio> -kernel <build>/src/astiakrn
set -Eeuo pipefail

if [[ $# -ne 1 ]]; then
    printf 'usage: %s <output.cpio>\n' "$0" >&2
    exit 2
fi

output="$1"
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
stub="${root}/src/boot/sparc64-sun4u/fixtures/init_stub.S"
layout="${root}/include/astia/arch/sparc64/user_layout.hpp"
cc="${CC:-clang}"
ld="${LD:-sparc64-linux-gnu-ld}"

[[ -f "$stub" ]] || { printf 'missing stub: %s\n' "$stub" >&2; exit 1; }
[[ -f "$layout" ]] || { printf 'missing layout: %s\n' "$layout" >&2; exit 1; }

base="$(grep -o 'image_base *= *0x[0-9a-fA-F]*' "$layout" | head -n 1 |
    grep -o '0x[0-9a-fA-F]*')"
[[ -n "$base" ]] || { printf 'cannot read image_base from %s\n' "$layout" >&2; exit 1; }

work="$(dirname -- "$output")/.sparc64-initrd.$$"
mkdir -p "$work"
trap 'rm -rf -- "$work"' EXIT

cat >"$work/init.ld" <<EOF
ENTRY(_start)
SECTIONS
{
    . = ${base};
    .text : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
}
EOF

"$cc" --target=sparcv9-linux-gnu -mcpu=ultrasparc -mbig-endian \
    -c "$stub" -o "$work/init.o"
"$ld" -T "$work/init.ld" -z max-page-size=8192 -z noseparate-code \
    "$work/init.o" -o "$work/init"

python3 - "$work/init" "$output" <<'PY'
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
        [('sbin', 0o040755), ('dev', 0o040755), ('proc', 0o040755),
         ('tmp', 0o040777)]):
    archive += entry(name, b'', mode, index + 1)
archive += entry('sbin/init', init, 0o100755, 10)
archive += entry('TRAILER!!!', b'', 0, 0)

output.write_bytes(archive)
print('wrote %s (%d bytes)' % (output, len(archive)))
PY
