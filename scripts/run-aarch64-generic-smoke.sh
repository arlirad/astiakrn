#!/usr/bin/env bash
# Boot the generic AArch64 kernel to a ring-3 init and check its exit status.
#
# QEMU treats an ELF -kernel image as bare metal, so it never advertises an
# initrd in the generated DTB (and does not load one).  The smoke test
# therefore supplies its own DTB with /chosen/linux,initrd-start/end and loads
# the initrd through -device loader at the address it declares.
set -Eeuo pipefail

die() {
    printf 'aarch64 generic userspace smoke: error: %s\n' "$*" >&2
    exit 1
}

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
build="${ASTIA_AARCH64_GENERIC_BUILD:-${root}/build/aarch64-generic}"
qemu="${QEMU:-qemu-system-aarch64}"
cmake_bin="${CMAKE:-cmake}"
cross_cc="${AARCH64_CC:-aarch64-linux-gnu-gcc}"
dtc_bin="${DTC:-dtc}"
toolchain="${root}/cmake/toolchain-aarch64-virt.cmake"
timeout_seconds="${ASTIA_AARCH64_GENERIC_TIMEOUT:-30}"
initrd_address=0x48000000

for tool in "$cmake_bin" "$qemu" "$cross_cc" "$dtc_bin" cpio; do
    command -v "$tool" >/dev/null 2>&1 ||
        die "required tool '$tool' is not available"
done

[[ -f "$toolchain" ]] || die "missing toolchain file: $toolchain"

"$cmake_bin" -S "$root" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DARCH=aarch64 \
    -DPLATFORM=virt \
    -DBOOT=virt \
    -DASTIA_AARCH64_GENERIC=ON \
    -DASTIA_BUILD_TESTS=OFF \
    -DCMAKE_BUILD_TYPE=Debug
"$cmake_bin" --build "$build" --target astiakrn --parallel

kernel="$build/src/astiakrn"
[[ -f "$kernel" ]] || die "build did not produce $kernel"

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

# A minimal static init: touch a stack page below the argv frame (a lazy
# stack fault the kernel must repair), read a thread-local (variant-I TLS at
# TP + 16), and exit (8) with that value (42).  It is linked above the user
# image base so the loader maps it as a user segment.
mkdir -p "$work/root/sbin" "$work/root/dev" "$work/root/tmp"
cat >"$work/init.S" <<'EOF'
    .section .tdata, "awT", %progbits
    .globl tls_value
    .balign 4
tls_value:
    .word 42

    .text
    .global _start
_start:
    sub sp, sp, #65536
    mov x0, #0x5a
    str x0, [sp]
    add sp, sp, #65536
    mrs x0, tpidr_el0
    ldr w0, [x0, #16]
    mov x8, #8
    svc #0
1:  b 1b
EOF
"$cross_cc" -nostdlib -static -Wl,-Ttext-segment=0x40000000 \
    -o "$work/root/sbin/init" "$work/init.S"

(
    cd "$work/root"
    find . -print | cpio -o --format=newc --quiet >"$work/initrd.cpio"
)

initrd_size="$(wc -c <"$work/initrd.cpio")"
initrd_end="$(printf '0x%x' $((initrd_address + initrd_size)))"

# Start from QEMU's own DTB so the memory/GIC/console nodes match the machine
# configuration, then declare the initrd the loader device places.
"$qemu" \
    -machine "virt,secure=off,virtualization=off,gic-version=3,dumpdtb=$work/base.dtb" \
    -cpu cortex-a57 -m 256M -smp 1 -display none -monitor none -nic none
"$dtc_bin" -I dtb -O dts -o "$work/base.dts" "$work/base.dtb" 2>/dev/null

python3 - "$work/base.dts" "$initrd_address" "$initrd_end" <<'PY'
import sys
from pathlib import Path

path, start, end = sys.argv[1], sys.argv[2], sys.argv[3]
text = Path(path).read_text()
at = text.find("chosen {")
if at < 0:
    raise SystemExit("QEMU DTB has no /chosen node")
at = text.find("\n", at) + 1
props = (
    f"\t\tlinux,initrd-start = <0x0 {start}>;\n"
    f"\t\tlinux,initrd-end = <0x0 {end}>;\n"
)
Path(path).write_text(text[:at] + props + text[at:])
PY
"$dtc_bin" -I dts -O dtb -o "$work/initrd.dtb" "$work/base.dts" >/dev/null 2>&1

timeout "$timeout_seconds" "$qemu" \
    -machine virt,secure=off,virtualization=off,gic-version=3 \
    -cpu cortex-a57 -m 256M -smp 1 \
    -display none -monitor none -serial "file:$work/serial.log" \
    -no-reboot -nic none \
    -kernel "$kernel" \
    -dtb "$work/initrd.dtb" \
    -device "loader,file=$work/initrd.cpio,addr=$initrd_address,force-raw=on" \
    >/dev/null 2>&1 || true

grep -q 'init launched pid=1' "$work/serial.log" || {
    tail -40 "$work/serial.log" >&2
    die "init was not launched"
}
grep -q 'init exited pid=1 status=10752' "$work/serial.log" || {
    tail -40 "$work/serial.log" >&2
    die "init did not exit with TLS value 42"
}

printf 'aarch64 generic userspace smoke: ok\n'
