#!/usr/bin/env bash
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load armv7-virt || {
    echo "no QEMU recipe for armv7-virt" >&2
    exit 2
}

PORT_NAME=armv7
PORT_ARCH=armv7
PORT_PLATFORM=virt
PORT_BOOT=virt
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-armv7-virt.cmake"
PORT_BUILD_DIR="${ASTIA_ARMV7_KERNEL_BUILD:-${PORT_ROOT}/build/armv7-virt}"
PORT_TARGET=astia_armv7_bringup
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_armv7_bringup"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_TIMEOUT="${ASTIA_ARMV7_VIRT_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_READELF="${READELF:-arm-none-eabi-readelf}"
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -cpu cortex-a15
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
(( entry_address == 0x40200000 )) ||
    port_die "unexpected ELF entry point $entry_address"

load_addresses="$("$PORT_READELF" -lW "$PORT_IMAGE" | awk '$1 == "LOAD" { print $4 }')"
[[ -n "$load_addresses" ]] || port_die "image has no LOAD segments"

while IFS= read -r address; do
    [[ "$address" =~ ^0x[0-9a-fA-F]+$ ]] ||
        port_die "cannot parse LOAD address '$address'"
    (( address >= 0x40100000 )) ||
        port_die "LOAD segment $address overlaps the 1 MiB QEMU DTB area"
done <<<"$load_addresses"

symbol_address() {
    local symbol="$1"
    local value
    value="$("$PORT_READELF" -sW "$PORT_IMAGE" |
        awk -v name="$symbol" '$8 == name { print $2; exit }')"
    [[ "$value" =~ ^[0-9a-fA-F]+$ ]] ||
        port_die "symbol '$symbol' is missing from $PORT_IMAGE"
    printf '%s\n' "$value"
}

vector_table="$(symbol_address __vector_table)"
vector_table_value=$((0x${vector_table}))

(( (vector_table_value & 0x1f) == 0 )) ||
    port_die "vector table is not 32-byte aligned"

port_run_qemu

port_require_marker 'ASTIA ARMV7 VIRT BOOT: EARLY STAGE'
port_require_pattern '^fdt: size=0x[0-9a-f]{8} memory=0x40000000\+0x[0-9a-f]{8} console=/pl011@9000000$'
port_require_marker 'ASTIA ARMV7 VIRT BOOT: MMU ON'

sctlr_hex="$(sed -nE 's/^mmu: sctlr=0x([0-9a-f]{8}) .*/\1/p' "$PORT_LOG" | head -n 1)"
[[ "$sctlr_hex" =~ ^[0-9a-f]{8}$ ]] || port_die "SCTLR diagnostic is missing"
(( (0x${sctlr_hex} & 1) == 1 )) || port_die "SCTLR.M is not set"

vbar_hex="$(sed -nE 's/^exception: vbar=0x([0-9a-f]{8})$/\1/p' "$PORT_LOG" | head -n 1)"
[[ "$vbar_hex" =~ ^[0-9a-f]{8}$ ]] || port_die "VBAR diagnostic is missing"
(( 0x${vbar_hex} == vector_table_value )) || port_die "VBAR is not the vector table"

port_require_marker 'ASTIA ARMV7 VIRT BOOT: EXCEPTION VECTORS'
port_require_marker 'gic: dist=0x08000000 cpu=0x08010000'
port_require_marker 'ASTIA ARMV7 VIRT BOOT: GIC READY'
port_require_pattern '^timer: frequency=0x[0-9a-f]{8} interval=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA ARMV7 VIRT BOOT: TIMER ARMED'
port_require_marker_count 'irq: timer=0x0000001e tick=0x00000001' 1
port_require_pattern '^timer: delivered=0x00000005 count=0x[0-9a-f]{16}$'
port_require_marker 'ASTIA ARMV7 VIRT BOOT: TIMER TICK OK'

port_require_marker 'ASTIA ARMV7 VIRT BOOT: SCHEDULER ARMED'
for round in 1 2 3; do
    port_require_marker_count "sched: A run=0x0000000${round}" 1
    port_require_marker_count "sched: B run=0x0000000${round}" 1
done
port_require_marker 'sched: B done'
port_require_marker 'sched: runs a=0x00000003 b=0x00000003'
port_require_marker 'vfp: switch ok'
port_require_marker 'ASTIA ARMV7 VIRT BOOT: SCHEDULER OK'
port_require_marker 'vfp: signal ok'
port_require_marker 'vfp: fork ok'
port_require_marker 'vfp: exec ok'

port_require_marker 'ASTIA ARMV7 VIRT BOOT: SVC PROBE'
port_require_pattern '^svc: imm=0x00000042 lr=0x[0-9a-f]{8} spsr=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA ARMV7 VIRT BOOT: SVC RETURNED'

port_require_marker 'ASTIA ARMV7 VIRT BOOT: USER MODE'
for number in 1 2 3; do
    port_require_marker "user: syscall=0x0000000${number}"
done
port_require_marker 'user: exit'
port_require_marker 'ASTIA ARMV7 VIRT BOOT: USER MODE OK'

port_require_ordered \
    'ASTIA ARMV7 VIRT BOOT: TIMER TICK OK' \
    'ASTIA ARMV7 VIRT BOOT: SCHEDULER ARMED' \
    'sched: A run=0x00000001' \
    'sched: B run=0x00000001' \
    'sched: A run=0x00000003' \
    'sched: B run=0x00000003' \
    'sched: B done' \
    'vfp: switch ok' \
    'ASTIA ARMV7 VIRT BOOT: SCHEDULER OK' \
    'vfp: signal ok' \
    'vfp: fork ok' \
    'vfp: exec ok' \
    'ASTIA ARMV7 VIRT BOOT: SVC PROBE' \
    'ASTIA ARMV7 VIRT BOOT: SVC RETURNED' \
    'ASTIA ARMV7 VIRT BOOT: USER MODE' \
    'user: syscall=0x00000001' \
    'user: syscall=0x00000002' \
    'user: syscall=0x00000003' \
    'user: exit' \
    'ASTIA ARMV7 VIRT BOOT: USER MODE OK'

port_pass
