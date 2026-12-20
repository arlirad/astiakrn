#!/usr/bin/env bash
set -Eeuo pipefail

# Generic-kernel smoke for the Allwinner A10: boots astiakrn on QEMU's
# cubieboard machine without an initrd.  Success means the whole init graph
# ran (init result=ok) and the only failure is the absent /sbin/init.
#
# Needs the armv7 platform-timer hook (arch install_source + the per-platform
# kernel window), so it only passes on a tree that carries it.

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load sun4i-cubieboard || {
    echo "no QEMU recipe for sun4i-cubieboard" >&2
    exit 2
}

PORT_NAME=sun4i-generic
PORT_ARCH=armv7
PORT_PLATFORM=sun4i
PORT_BOOT=sun4i
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-armv7-sun4i.cmake"
PORT_BUILD_DIR="${ASTIA_SUN4I_GENERIC_BUILD:-${PORT_ROOT}/build/sun4i-a10-generic}"
PORT_TARGET=astiakrn
PORT_IMAGE="${PORT_BUILD_DIR}/src/astiakrn"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_TIMEOUT="${ASTIA_SUN4I_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_READELF="${READELF:-arm-none-eabi-readelf}"
PORT_CMAKE_ARGS=(
    -DASTIA_SUN4I_GENERIC=ON
    -DASTIA_ARMV7_KERNEL_WINDOW_BASE=0x01000000
)
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -m "$PORT_QEMU_MEMORY"
    -display none
    -monitor none
    -serial stdio
    -no-reboot
    -nic none
)

# shellcheck source=port-smoke-common.sh
source "${PORT_ROOT}/scripts/port-smoke-common.sh"

port_require_tools
port_configure
port_build

header="$("$PORT_READELF" -h "$PORT_IMAGE")"
grep -q 'Class:.*ELF32' <<<"$header" || port_die "image is not ELF32"
grep -q 'Machine:.*ARM' <<<"$header" || port_die "image is not ARM"
grep -q 'Type:.*EXEC' <<<"$header" || port_die "image is not a static executable"

entry_address="$(awk '/Entry point address:/ { print $4 }' <<<"$header")"
[[ "$entry_address" =~ ^0x[0-9a-fA-F]+$ ]] ||
    port_die "cannot parse ELF entry point '$entry_address'"
(( entry_address == 0x40008000 )) ||
    port_die "unexpected ELF entry point $entry_address"

port_run_qemu

port_require_marker 'ASTIA SUN4I A10 BOOT: GENERIC STAGE'
port_require_pattern \
    'handoff: kind=(none|atags|fdt) r2=0x[0-9a-f]{8} regions=0x[0-9a-f]{8} limit=0x[0-9a-f]{8}'
port_require_marker 'ASTIA SUN4I A10 BOOT: MMU ON'
port_require_pattern 'mmu: sctlr=0x[0-9a-f]{8} uart-lsr=0x[0-9a-f]{8}'
port_require_marker 'ASTIA SUN4I A10 BOOT: ENTERING KMAIN'

port_require_pattern 'core: version='
port_require_pattern 'core: init result=ok'
port_require_pattern 'core: unable to launch init path=/sbin/init'
port_require_pattern 'KERNEL PANIC'

# The arch must never fault on the absent generic timer.
port_reject_pattern 'exception: kind='

port_pass
