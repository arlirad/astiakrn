#!/usr/bin/env bash
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load sun4i-cubieboard || {
    echo "no QEMU recipe for sun4i-cubieboard" >&2
    exit 2
}

PORT_NAME=sun4i
PORT_ARCH=armv7
PORT_PLATFORM=sun4i
PORT_BOOT=sun4i
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-armv7-sun4i.cmake"
PORT_BUILD_DIR="${ASTIA_SUN4I_KERNEL_BUILD:-${PORT_ROOT}/build/sun4i-a10}"
PORT_TARGET=astia_sun4i_bringup
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_sun4i_bringup"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_TIMEOUT="${ASTIA_SUN4I_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_READELF="${READELF:-arm-none-eabi-readelf}"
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

load_addresses="$("$PORT_READELF" -lW "$PORT_IMAGE" | awk '$1 == "LOAD" { print $4 }')"
[[ -n "$load_addresses" ]] || port_die "image has no LOAD segments"

while IFS= read -r address; do
    [[ "$address" =~ ^0x[0-9a-fA-F]+$ ]] ||
        port_die "cannot parse LOAD address '$address'"
    (( address >= 0x40008000 )) ||
        port_die "LOAD segment $address overlaps the u-boot/ATAGS area below the kernel base"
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

port_require_marker 'ASTIA SUN4I A10 BOOT: EARLY STAGE'
port_require_pattern '^entry: r0=0x[0-9a-f]{8} r1=0x[0-9a-f]{8} r2=0x[0-9a-f]{8} cpsr=0x[0-9a-f]{8}$'
port_require_pattern '^handoff: r2magic=0x[0-9a-f]{8} \((none|fdt|atags)\)$'

vbar_hex="$(sed -nE 's/^exception: vbar=0x([0-9a-f]{8})$/\1/p' "$PORT_LOG" | head -n 1)"
[[ "$vbar_hex" =~ ^[0-9a-f]{8}$ ]] || port_die "VBAR diagnostic is missing"
(( 0x${vbar_hex} == vector_table_value )) || port_die "VBAR is not the vector table"

port_require_marker 'ASTIA SUN4I A10 BOOT: EXCEPTION VECTORS'
port_require_marker 'intc: base=0x01c20400 banks=0x00000003'
port_require_marker 'timer: clock=0x016e3600 interval=0x0003a980'
port_require_marker 'ASTIA SUN4I A10 BOOT: TIMER ARMED'

for tick in 1 2 3 4 5; do
    port_require_marker_count "irq: timer=0x00000016 tick=0x0000000${tick}" 1
done

port_require_pattern '^timer: delivered=0x00000005 cur=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA SUN4I A10 BOOT: TIMER TICK OK'

port_require_marker 'timer-source: hz=0x016e3600 mask=0xffffffff max=0x80000000'
port_reject_pattern '^timer-source: delta=0x00000000$'
port_require_pattern '^timer-source: delta=0x[0-9a-f]{8}$'

port_pass
