#!/usr/bin/env bash
# Build the riscv64 realtime-signals /sbin/init payload and its cpio initrd.
#
# Boot the result on the riscv64 virt kernel:
#   qemu-system-riscv64 -machine virt -bios default -m 256M -smp 1 -nographic \
#       -initrd tests/integration/riscv64-rt-signals/initrd.cpio \
#       -kernel <build>/src/astiakrn
# The kernel reap line carries the fixture result: status 0x57 << 8 means all
# checks passed (see rt-signals.c).
set -Eeuo pipefail

here="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
kernel="${ASTIA_KERNEL:-$(cd -- "$here/../../.." && pwd)}"
clang_bin="${CLANG:-clang}"
resource="$("$clang_bin" --target=riscv64-unknown-elf -print-resource-dir)"

"$clang_bin" --target=riscv64-unknown-elf \
    -march=rv64gc_zicsr_zifencei_zicntr -mabi=lp64d -mcmodel=medany \
    -msmall-data-limit=0 \
    -nostdinc -ffreestanding -fno-builtin -fno-pic -fno-pie \
    -fno-stack-protector -fno-asynchronous-unwind-tables \
    -isystem "$resource/include" -isystem "$kernel/include" \
    -isystem "$kernel/include/arch/riscv64" \
    -nostdlib -static -fuse-ld=lld -Wl,-T,"$here/init.ld" \
    -Wl,--build-id=none -Wl,-e,_start \
    -o "$here/init" "$here/rt-signals.c"

rm -rf "$here/root"
mkdir -p "$here/root/sbin" "$here/root/dev" "$here/root/tmp"
cp "$here/init" "$here/root/sbin/init"
(cd "$here/root" && find . | cpio -o -H newc --quiet >"$here/initrd.cpio")
printf 'built %s (%s bytes)\n' "$here/initrd.cpio" "$(wc -c <"$here/initrd.cpio")"
