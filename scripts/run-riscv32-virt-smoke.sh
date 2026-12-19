#!/usr/bin/env bash
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load riscv32-virt || {
    echo "no QEMU recipe for riscv32-virt" >&2
    exit 2
}

PORT_NAME=riscv32
PORT_ARCH=riscv32
PORT_PLATFORM=virt
PORT_BOOT=virt
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-riscv32-virt.cmake"
PORT_BUILD_DIR="${ASTIA_RISCV32_KERNEL_BUILD:-${PORT_ROOT}/build/riscv32-virt}"
PORT_TARGET=astia_riscv32_bringup
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_riscv32_bringup"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_TIMEOUT="${ASTIA_RISCV32_VIRT_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_READELF="${READELF:-readelf}"
# The stage shuts down through SBI SRST, so a timeout is a real failure.
PORT_QEMU_STRICT_EXIT=1
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -bios default
    -m "$PORT_QEMU_MEMORY"
    -smp 1
    -nographic
)

# shellcheck source=port-smoke-common.sh
source "${PORT_ROOT}/scripts/port-smoke-common.sh"

port_require_tools
port_configure
port_build

port_require_elf_class ELF32
port_require_elf_machine RISC-V
port_require_elf_type EXEC
port_require_entry 0x80200000

load_addresses="$("$PORT_READELF" -lW "$PORT_IMAGE" | awk '$1 == "LOAD" { print $4 }')"
[[ -n "$load_addresses" ]] || port_die "image has no LOAD segments"

while IFS= read -r address; do
    [[ "$address" =~ ^0x[0-9a-fA-F]+$ ]] ||
        port_die "cannot parse LOAD address '$address'"
    (( address >= 0x80200000 )) ||
        port_die "LOAD segment $address overlaps the OpenSBI firmware area"
done <<<"$load_addresses"

trap_vector="$(port_symbol_address __trap_vector)"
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

port_reject_pattern 'fdt: error='
port_reject_pattern 'page-map: error'
port_reject_pattern 'EXCEPTION HALT'

port_pass
