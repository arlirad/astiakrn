#!/usr/bin/env bash
# Boot the ppc32 early-boot stage on QEMU ppce500 and assert its markers.
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load ppc-e500 || {
    echo "no QEMU recipe for ppc-e500" >&2
    exit 2
}

PORT_NAME=ppc32
PORT_ARCH=ppc
PORT_PLATFORM=e500
PORT_BOOT=virt
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-ppc-e500.cmake"
PORT_BUILD_DIR="${ASTIA_PPC_KERNEL_BUILD:-${PORT_ROOT}/build/ppc-e500}"
PORT_TARGET=astia_ppc_bringup
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_ppc_bringup"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_TIMEOUT="${ASTIA_PPC_VIRT_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_READELF="${READELF:-readelf}"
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
grep -q 'Data:.*big endian' <<<"$header" || port_die "image is not big-endian"
grep -q 'Machine:.*PowerPC' <<<"$header" || port_die "image is not PowerPC"
grep -q 'Type:.*EXEC' <<<"$header" || port_die "image is not a static executable"

entry_address="$(awk '/Entry point address:/ { print $4 }' <<<"$header")"
[[ "$entry_address" =~ ^0x[0-9a-fA-F]+$ ]] ||
    port_die "cannot parse ELF entry point '$entry_address'"
(( entry_address == 0x01000000 )) ||
    port_die "unexpected ELF entry point $entry_address"

load_addresses="$("$PORT_READELF" -lW "$PORT_IMAGE" | awk '$1 == "LOAD" { print $4 }')"
[[ -n "$load_addresses" ]] || port_die "image has no LOAD segments"

while IFS= read -r address; do
    [[ "$address" =~ ^0x[0-9a-fA-F]+$ ]] ||
        port_die "cannot parse LOAD address '$address'"
    (( address >= 0x01000000 && address < 0x02800000 )) ||
        port_die "LOAD segment $address is outside the expected low-RAM window"
done <<<"$load_addresses"

port_run_qemu

port_require_marker 'ASTIA PPC BOOT: EARLY STAGE'
port_require_marker 'ASTIA PPC BOOT: MMU ON'
port_require_pattern '^dtb: address=0x[0-9a-f]{8} size=0x[0-9a-f]{8} parse=0x00 \(none\)$'
port_require_pattern '^memory: base=0x[0-9a-f]{9} size=0x[0-9a-f]{9}$'
port_require_pattern '^ccsr: base=0xfe0000000 size=0x000100000$'
port_require_pattern '^uart: base=0xfe0004500 size=0x000000100$'
port_require_pattern '^uart: ea=0xe0004500 clock=0x[0-9a-f]{8}$'
port_require_pattern '^timebase: 0x[0-9a-f]{8} msr=0x00000030 tlb-entries=0x06$'
port_require_marker 'ASTIA PPC BOOT: EXCEPTION VECTORS'
port_require_pattern '^timer: reload=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA PPC BOOT: TIMER ARMED'

port_require_marker 'ASTIA PPC BOOT: TLB0 PID ISOLATION'
port_require_pattern '^tlb0: pid-a=0xaaaaaaaa pid-b=0xbbbbbbbb$'
port_require_marker 'ASTIA PPC BOOT: TLB0 PID ISOLATION OK'

# A kernel window installed in the parent after the child address space was
# created still resolves in both the child and an unrelated nonzero-PID map
# through the global TLB1, then disappears from all translations after unmap.
# ppc32 has no kernel-half top-level entries to propagate (#530, #564).
port_require_marker 'ASTIA PPC BOOT: PAGE MAP KERNEL-HALF'
port_require_pattern '^page-map: child=0x[0-9a-f]{2} parent-translate=0x[0-9a-f]{8} child-translate=0x[0-9a-f]{8} unrelated-translate=0x[0-9a-f]{8} after-unmap=0x[0-9a-f]{8},0x[0-9a-f]{8},0x[0-9a-f]{8}$'
port_require_marker 'ASTIA PPC BOOT: PAGE MAP KERNEL-HALF OK'

# The nesting guard stops a fault taken inside a handler.  The bring-up
# injects an unmapped load whose IVOR2/IVOR13 handler then executes a trap
# (IVOR6); both faults must be reported and the CPU must halt instead of
# recursing until the stack is exhausted.
port_require_marker 'ASTIA PPC BOOT: NESTED EXCEPTION GUARD'
port_require_marker 'ASTIA PPC PANIC: NESTED EXCEPTION'
port_require_pattern '^nested-outer: exception=0x0[2d] srr0=0x[0-9a-f]{8} srr1=0x[0-9a-f]{8}$'
port_require_pattern '^nested-inner: exception=0x06 srr0=0x[0-9a-f]{8} srr1=0x[0-9a-f]{8} esr=0x[0-9a-f]{8} dear=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA PPC PANIC: NESTED EXCEPTION HALT'
port_reject_marker 'ASTIA PPC BOOT: NESTED EXCEPTION GUARD FAILED'

port_require_ordered \
    'ASTIA PPC BOOT: TIMER TICK 1' \
    'ASTIA PPC BOOT: TIMER TICK 2' \
    'ASTIA PPC BOOT: TIMER TICK 3' \
    'ASTIA PPC BOOT: TIMER TICK 4' \
    'ASTIA PPC BOOT: TIMER TICK 5' \
    'ASTIA PPC BOOT: TIMER PROOF OK'

# Alternate save/restore register pairs (#456): a live critical input
# (IVOR0) and single-step debug interrupt (IVOR15) take and return through
# CSRR0/CSRR1, and the synthetic entries prove the CSRR/MCSRR frame capture
# including the user-mode stack switch.  entry= is the MSR[CE,DE,EE] the
# handler saw (must be 0: masked on entry), ce=/de= is whether the return
# CSRR0/CSRR1, and the synthetic entries prove the CSRR/MCSRR frame capture -
# every interrupt-class vector - including the user-mode stack switch.  IVOR12
# is synthetic only: QEMU's Book E watchdog model never raises TSR[WIS].
# instruction restored the enable bit from the saved pair (#655).
port_require_marker 'ASTIA PPC BOOT: NONCRITICAL MASK OK'
port_require_pattern '^noncritical: count=0x01 entry=0x00 ce=0x1$'
port_require_marker 'ASTIA PPC BOOT: CRITICAL INPUT OK'
port_require_pattern '^critical: count=0x01 srr0=0x[0-9a-f]{8} srr1=0x[0-9a-f]{8} entry=0x00 ce=0x1$'
port_require_marker 'ASTIA PPC BOOT: DEBUG INTERRUPT OK'
port_require_pattern '^debug: count=0x01 srr0=0x[0-9a-f]{8} srr1=0x[0-9a-f]{8} entry=0x00 de=0x1$'
port_require_marker 'ASTIA PPC BOOT: RETURN PAIR CAPTURE OK'
port_require_pattern '^return-pair: csrr=0x1 user=0x1 wdt=0x1 dbg=0x1 mcsrr=0x1 rfmci=0x0$'

! grep -Fq 'fault: exception=' "$PORT_LOG" || port_die "guest reported an exception"

port_pass
