#!/usr/bin/env bash
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"

PORT_NAME=riscv32
PORT_ARCH=riscv32
PORT_PLATFORM=virt
PORT_BOOT=virt
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-riscv32-virt.cmake"
PORT_BUILD_DIR="${ASTIA_RISCV32_KERNEL_BUILD:-${PORT_ROOT}/build/riscv32-virt}"
PORT_TARGET=astia_riscv32_bringup
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_riscv32_bringup"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_TIMEOUT="${ASTIA_RISCV32_VIRT_TIMEOUT:-20}"
PORT_QEMU="${QEMU:-qemu-system-riscv32}"
PORT_READELF="${READELF:-readelf}"
PORT_QEMU_ARGS=(
    -machine virt
    -bios default
    -m 256M
    -smp 1
    -nographic
)

# shellcheck source=port-smoke-common.sh
source "${PORT_ROOT}/scripts/port-smoke-common.sh"

port_require_tools
port_configure
port_build

header="$("$PORT_READELF" -h "$PORT_IMAGE")"
grep -q 'Class:.*ELF32' <<<"$header" || port_die "image is not ELF32"
grep -q 'Machine:.*RISC-V' <<<"$header" || port_die "image is not RISC-V"
grep -q 'Type:.*EXEC' <<<"$header" || port_die "image is not a static executable"

entry_address="$(awk '/Entry point address:/ { print $4 }' <<<"$header")"
[[ "$entry_address" =~ ^0x[0-9a-fA-F]+$ ]] ||
    port_die "cannot parse ELF entry point '$entry_address'"
(( entry_address == 0x80200000 )) ||
    port_die "unexpected ELF entry point $entry_address"

load_addresses="$("$PORT_READELF" -lW "$PORT_IMAGE" | awk '$1 == "LOAD" { print $4 }')"
[[ -n "$load_addresses" ]] || port_die "image has no LOAD segments"

while IFS= read -r address; do
    [[ "$address" =~ ^0x[0-9a-fA-F]+$ ]] ||
        port_die "cannot parse LOAD address '$address'"
    (( address >= 0x80200000 )) ||
        port_die "LOAD segment $address overlaps the OpenSBI firmware area"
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

trap_vector="$(symbol_address __trap_vector)"
(( (0x${trap_vector} & 0x3) == 0 )) ||
    port_die "trap vector 0x${trap_vector} is not 4-byte aligned"

port_run_qemu

port_require_marker 'ASTIA RISCV32 VIRT BOOT: EARLY STAGE'
port_require_pattern '^entry: hart=0x[0-9a-f]{8} dtb=0x[0-9a-f]{8} sstatus=0x[0-9a-f]{8}$'
port_require_pattern '^fdt: at=0x[0-9a-f]{8} size=0x[0-9a-f]{8} memory=0x80000000\+0x[0-9a-f]{8} console=/soc/serial@10000000$'
port_require_pattern '^plic: base=0x0c000000 size=0x[0-9a-f]{8} timebase=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA RISCV32 VIRT BOOT: SV32 ON'

satp_hex="$(sed -nE 's/^page-map: satp=0x([0-9a-f]{8}) uart-lsr=0x[0-9a-f]+$/\1/p' "$PORT_LOG" | head -n 1)"
[[ "$satp_hex" =~ ^[0-9a-f]{8}$ ]] || port_die "SATP diagnostic is missing"
(( (0x${satp_hex} & 0x80000000) != 0 )) || port_die "SATP does not select Sv32"

stvec_hex="$(sed -nE 's/^trap: stvec=0x([0-9a-f]{8})$/\1/p' "$PORT_LOG" | head -n 1)"
[[ "$stvec_hex" =~ ^[0-9a-f]{8}$ ]] || port_die "STVEC diagnostic is missing"
(( 0x${stvec_hex} == 0x${trap_vector} )) || port_die "STVEC is not the trap vector"

port_require_marker 'ASTIA RISCV32 VIRT BOOT: EXCEPTION VECTORS'
port_require_pattern '^plic: context=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA RISCV32 VIRT BOOT: PLIC READY'
port_require_pattern '^timer: frequency=0x[0-9a-f]{8} interval=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA RISCV32 VIRT BOOT: TIMER ARMED'
port_require_marker 'irq: timer tick=0x00000001'
port_require_pattern '^timer: delivered=0x00000005 time=0x[0-9a-f]{16}$'
port_require_marker 'ASTIA RISCV32 VIRT BOOT: TIMER TICK OK'

if grep -qF 'fdt: error=' "$PORT_LOG"; then
    port_die "unexpected failure marker: fdt: error="
fi
if grep -qF 'page-map: error' "$PORT_LOG"; then
    port_die "unexpected failure marker: page-map: error"
fi
if grep -qF 'EXCEPTION HALT' "$PORT_LOG"; then
    port_die "unexpected failure marker: EXCEPTION HALT"
fi

port_pass
