#!/usr/bin/env bash
# Build the minimal RISC-V 64-bit bring-up initrd.
#
#   make-riscv-initrd.sh [--signal] <output.cpio>
#
# --signal packs fixtures/init_signal_stub.c instead of the resident stub: it
# installs a SIGUSR1 handler that exits 7, so a successful run logs
# "init exited ... status=1792".
#
# The archive is a newc/cpio image carrying a freestanding /sbin/init that
# yields forever (src/boot/virt/arch/riscv64/fixtures/init_stub.S), plus the /dev
# and /tmp mount points the kernel expects.  The init ELF is linked at the
# port's user image base, read from
# include/arch/riscv64/astia/arch/user_layout.hpp.
#
# Environment: CC (default clang), MARCH/MABI (default rv64gc_zicsr_zifencei_
# zicntr / lp64d).  Boot it with:
#   qemu-system-riscv64 -machine virt -bios default -m 256M -nographic \
#       -initrd <output.cpio> -kernel <build>/src/astiakrn
set -Eeuo pipefail

mode="resident"

if [[ $# -eq 2 && "$1" == "--signal" ]]; then
    mode="signal"
    shift
fi

if [[ $# -ne 1 ]]; then
    printf 'usage: %s [--signal] <output.cpio>\n' "$0" >&2
    exit 2
fi

output="$1"
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
stub="${root}/src/boot/virt/arch/riscv64/fixtures/init_stub.S"

if [[ "$mode" == "signal" ]]; then
    stub="${root}/src/boot/virt/arch/riscv64/fixtures/init_signal_stub.c"
fi
layout="${root}/include/arch/riscv64/astia/arch/user_layout.hpp"
cc="${CC:-clang}"
march="${MARCH:-rv64gc_zicsr_zifencei_zicntr}"
mabi="${MABI:-lp64d}"

[[ -f "$stub" ]] || { printf 'missing stub: %s\n' "$stub" >&2; exit 1; }
[[ -f "$layout" ]] || { printf 'missing layout: %s\n' "$layout" >&2; exit 1; }

base="$(grep -o 'image_base *= *0x[0-9a-fA-F]*' "$layout" | head -n 1 |
    grep -o '0x[0-9a-fA-F]*')"
[[ -n "$base" ]] || { printf 'cannot read image_base from %s\n' "$layout" >&2; exit 1; }

work="$(dirname -- "$output")/.riscv64-initrd.$$"
mkdir -p "$work"
trap 'rm -rf -- "$work"' EXIT

cat >"$work/init.ld" <<EOF
ENTRY(_start)
SECTIONS
{
    . = ${base};
    .text : { *(.text .text.*) *(.rodata .rodata.*) }
    . = ALIGN(0x1000);
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
}
EOF

"$cc" --target=riscv64-unknown-elf \
    "-march=${march}" "-mabi=${mabi}" -mcmodel=medany \
    -nostdlib -fuse-ld=lld -T "$work/init.ld" \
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
