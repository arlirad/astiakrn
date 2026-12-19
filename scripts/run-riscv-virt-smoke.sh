#!/usr/bin/env bash
set -Eeuo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${root}/scripts/port-qemu.sh"
port_qemu_load riscv64-virt || {
    echo "no QEMU recipe for riscv64-virt" >&2
    exit 2
}

PORT_ROOT="$root"
PORT_NAME="riscv64"
PORT_ARCH="riscv64"
PORT_PLATFORM="virt"
PORT_BOOT="virt"
PORT_TOOLCHAIN="${root}/cmake/toolchain-riscv64-virt.cmake"
PORT_BUILD_DIR="${ASTIA_RISCV64_KERNEL_BUILD:-${root}/build/riscv64-virt}"
PORT_TARGET="astia_riscv64_bringup"
PORT_IMAGE="${PORT_BUILD_DIR}/src/${PORT_TARGET}"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -bios default
    -cpu rv64
    -m "$PORT_QEMU_MEMORY"
    -smp 1
    -nographic
)
PORT_READELF="${READELF:-riscv64-linux-gnu-readelf}"
PORT_TIMEOUT="${ASTIA_RISCV64_VIRT_TIMEOUT:-$PORT_QEMU_TIMEOUT}"

# shellcheck source=port-smoke-common.sh
source "${root}/scripts/port-smoke-common.sh"

if ! command -v "$PORT_READELF" >/dev/null 2>&1; then
    PORT_READELF=readelf
fi

port_require_tools
port_configure
port_build

header="$("$PORT_READELF" -h "$PORT_IMAGE")"
grep -q 'Class:.*ELF64' <<<"$header" ||
    port_die "image is not ELF64"
grep -q 'Machine:.*RISC-V' <<<"$header" ||
    port_die "image is not RISC-V"
grep -q 'Type:.*EXEC' <<<"$header" ||
    port_die "image is not a static executable"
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

trap_vector="$("$PORT_READELF" -sW "$PORT_IMAGE" |
    awk '$8 == "__trap_vector" { print $2; found = 1 } END { exit !found }')"
[[ "$trap_vector" =~ ^[0-9a-fA-F]+$ ]] ||
    port_die "symbol '__trap_vector' is missing from $PORT_IMAGE"
(( (0x${trap_vector} & 0x3) == 0 )) ||
    port_die "trap vector 0x${trap_vector} is not 4-byte aligned"

port_run_qemu

port_require_marker 'ASTIA RISCV VIRT BOOT: EARLY STAGE'
port_require_pattern '^fdt: at=0x[0-9a-f]+ size=0x[0-9a-f]+ memory=0x[0-9a-f]+\+0x[0-9a-f]+ console=/soc/serial@10000000$'
port_require_pattern '^plic: base=0x0{8}0c000000 size=0x[0-9a-f]+ timebase=0x[0-9a-f]+$'
port_require_marker 'ASTIA RISCV VIRT BOOT: SV39 ON'
port_require_marker 'ASTIA RISCV VIRT BOOT: EXCEPTION VECTORS'
port_require_marker 'ASTIA RISCV VIRT BOOT: PLIC READY'
port_require_marker 'ASTIA RISCV VIRT BOOT: TIMER ARMED'
port_require_marker 'ASTIA RISCV VIRT BOOT: TIMER TICK OK'
port_require_pattern '^timer: delivered=0x0{15}5 time=0x[0-9a-f]+$'
port_require_marker_count 'irq: timer tick=0x0000000000000005' 1

if grep -qE 'fdt: error=|page-map: error|EXCEPTION HALT' "$PORT_LOG"; then
    port_die "unexpected failure marker in the serial log"
fi

port_pass
