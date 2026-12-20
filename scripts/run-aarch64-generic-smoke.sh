#!/usr/bin/env bash
# Boot the generic AArch64 kernel to a ring-3 init and check its exit status.
#
# QEMU treats an ELF -kernel image as bare metal, so it never advertises an
# initrd in the generated DTB (and does not load one).  The smoke test
# therefore supplies its own DTB with /chosen/linux,initrd-start/end and loads
# the initrd through -device loader at the address it declares.
#
# The shared build/QEMU/marker plumbing comes from port-smoke-common.sh; this
# wrapper only supplies the AArch64 machine arguments and the initrd fixture.
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load aarch64-virt || {
    echo "no QEMU recipe for aarch64-virt" >&2
    exit 2
}

PORT_NAME=aarch64-generic
PORT_ARCH=aarch64
PORT_PLATFORM=virt
PORT_BOOT=virt
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-aarch64-virt.cmake"
PORT_BUILD_DIR="${PORT_ROOT}/build/aarch64-generic"
PORT_TARGET=astiakrn
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_READELF="${READELF:-readelf}"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_TIMEOUT="${ASTIA_AARCH64_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
PORT_CMAKE="${CMAKE:-cmake}"
PORT_CMAKE_GENERATOR=Ninja
PORT_CMAKE_ARGS=(-DASTIA_AARCH64_GENERIC=ON)
PORT_QEMU_ARGS=()
PORT_PASS_MESSAGE='aarch64 generic userspace smoke: ok'
PORT_QEMU_STRICT_EXIT=0

cross_cc="${AARCH64_CC:-aarch64-linux-gnu-gcc}"
dtc_bin="${DTC:-dtc}"
initrd_address=0x48000000

# Keep the pre-contract environment names working.
if [[ -n "${ASTIA_AARCH64_GENERIC_BUILD:-}" ]]; then
    ASTIA_AARCH64_KERNEL_BUILD="${ASTIA_AARCH64_KERNEL_BUILD:-${ASTIA_AARCH64_GENERIC_BUILD}}"
fi
if [[ -n "${ASTIA_AARCH64_GENERIC_TIMEOUT:-}" ]]; then
    ASTIA_AARCH64_TIMEOUT="${ASTIA_AARCH64_TIMEOUT:-${ASTIA_AARCH64_GENERIC_TIMEOUT}}"
fi

# shellcheck source=port-smoke-common.sh
source "${PORT_ROOT}/scripts/port-smoke-common.sh"

PORT_IMAGE="${PORT_BUILD_DIR}/src/astiakrn"

port_require_tools
for tool in "$cross_cc" "$dtc_bin" cpio python3; do
    command -v "$tool" >/dev/null 2>&1 ||
        port_die "required tool '$tool' is not available"
done

port_configure
port_build

port_require_elf_class ELF64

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
"$cross_cc" -nostdlib -static -Wl,-Ttext-segment=0x50000000 \
    -o "$work/root/sbin/init" "$work/init.S"

(
    cd "$work/root"
    find . -print | cpio -o --format=newc --quiet >"$work/initrd.cpio"
)

initrd_size="$(wc -c <"$work/initrd.cpio")"
initrd_end="$(printf '0x%x' $((initrd_address + initrd_size)))"

# Start from QEMU's own DTB so the memory/GIC/console nodes match the machine
# configuration, then declare the initrd the loader device places.
"$PORT_QEMU" \
    $PORT_QEMU_MACHINE,dumpdtb=$work/base.dtb \
    -cpu cortex-a57 -m "$PORT_QEMU_MEMORY" -smp 4 -display none -monitor none -nic none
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

PORT_LOG="$work/serial.log"
PORT_QEMU_OUTPUT="$work/qemu.log"
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -cpu cortex-a57 -m "$PORT_QEMU_MEMORY" -smp 4
    -display none -monitor none -serial "file:$work/serial.log"
    -no-reboot -nic none
    -dtb "$work/initrd.dtb"
    -device "loader,file=$work/initrd.cpio,addr=$initrd_address,force-raw=on"
)

port_run_qemu

port_require_pattern 'init launched pid=1'
port_require_pattern 'init exited pid=1 status=10752'

port_pass
