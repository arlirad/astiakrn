#!/usr/bin/env bash
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load sparc-sun4m || {
    echo "no QEMU recipe for sparc-sun4m" >&2
    exit 2
}

# The SPARC port links with GNU binutils for sparc-elf; point
# ASTIA_SPARC_BINUTILS at its prefix to make the tools discoverable.
if [[ -n "${ASTIA_SPARC_BINUTILS:-}" ]]; then
    PATH="${ASTIA_SPARC_BINUTILS}/bin:${PATH}"
    export PATH
fi

PORT_NAME=sparc
PORT_ARCH=sparc
PORT_PLATFORM=sun4m
PORT_BOOT=sun4m
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-sparc-sun4m.cmake"
PORT_BUILD_DIR="${ASTIA_SPARC_KERNEL_BUILD:-${PORT_ROOT}/build/sparc-sun4m}"
PORT_TARGET=astia_sparc_bringup
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_sparc_bringup"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_TIMEOUT="${ASTIA_SPARC_VIRT_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_READELF="${READELF:-sparc-elf-readelf}"
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -nographic
    -monitor none
    -no-reboot
)

# shellcheck source=port-smoke-common.sh
source "${PORT_ROOT}/scripts/port-smoke-common.sh"

port_require_tools
port_configure
port_build

header="$("$PORT_READELF" -h "$PORT_IMAGE")"
grep -q 'Class:.*ELF32' <<<"$header" || port_die "image is not ELF32"
grep -q 'Machine:.*Sparc' <<<"$header" || port_die "image is not SPARC"
grep -q 'Type:.*EXEC' <<<"$header" || port_die "image is not a static executable"

entry_address="$(awk '/Entry point address:/ { print $4 }' <<<"$header")"
[[ "$entry_address" =~ ^0x[0-9a-fA-F]+$ ]] ||
    port_die "cannot parse ELF entry point '$entry_address'"
(( entry_address == 0x4000 )) ||
    port_die "unexpected ELF entry point $entry_address"

# QEMU's sun4m loader subtracts 0xf0000000 from every load address and
# OpenBIOS enters the client at 0x4000, so each LOAD segment must have
# PhysAddr = 0xf0000000 + VirtAddr with the virtual address inside RAM.
"$PORT_READELF" -lW "$PORT_IMAGE" |
    awk '$1 == "LOAD" { print $3, $4 }' |
    while read -r virtual physical; do
        [[ "$virtual" =~ ^0x[0-9a-fA-F]+$ && "$physical" =~ ^0x[0-9a-fA-F]+$ ]] ||
            port_die "cannot parse LOAD address '$virtual/$physical'"
        (( virtual >= 0x4000 )) ||
            port_die "LOAD segment $virtual overlaps the fw_cfg kernel window"
        (( physical - 0xf0000000 == virtual )) ||
            port_die "LOAD segment $virtual is not loaded at 0xf0000000+$virtual"
    done

symbol_address() {
    local symbol="$1"
    local value
    value="$("$PORT_READELF" -sW "$PORT_IMAGE" |
        awk -v name="$symbol" '$8 == name { print $2; exit }')"
    [[ "$value" =~ ^[0-9a-fA-F]+$ ]] ||
        port_die "symbol '$symbol' is missing from $PORT_IMAGE"
    printf '%s\n' "$value"
}

trap_table="$(symbol_address __trap_table)"
trap_table_value=$((0x${trap_table}))

(( (trap_table_value & 0xfff) == 0 )) ||
    port_die "trap table is not 4096-byte aligned"

port_run_qemu

# The firmware console emits CRLF while the stage's direct ESCC path emits
# LF only; normalize before exact-line marker checks.
sed -i 's/\r$//' "$PORT_LOG"

port_require_marker 'ASTIA SPARC SUN4M BOOT: EARLY STAGE'
port_require_pattern '^handoff: magic=0x10010407 version=0x00000003 printrev=0x00020019 root=0x[0-9a-f]{8}$'
port_require_pattern '^memory: base=0x[0-9a-f]{8} size=0x[0-9a-f]{8}$'
port_require_pattern '^console: prom=0xffdd3000 base=0x71100000 clock=0x0a21fe80$'
port_require_pattern '^slavio: timer=0x71d10000 intcpu=0x71e00000 intmaster=0x71e10000$'
port_require_marker 'ASTIA SPARC SUN4M BOOT: HANDOFF OK'
port_require_marker 'ASTIA SPARC SUN4M BOOT: MMU ON'
port_require_marker 'mmu: control=0x04000001 context=0x00000001'
port_require_marker 'ASTIA SPARC SUN4M BOOT: TRAPS READY'
port_require_marker 'ASTIA SPARC SUN4M BOOT: TIMER ARMED'
port_require_marker 'timer: delivered=0x00000005'
port_require_marker 'ASTIA SPARC SUN4M BOOT: TIMER TICK OK'
port_require_marker 'ASTIA SPARC SUN4M BOOT: TRAP PROBE'
port_require_marker 'probe: traps=0x00000001 last=0x000000c2'
port_require_marker 'ASTIA SPARC SUN4M BOOT: TRAP RETURNED'
port_require_marker 'ASTIA SPARC SUN4M BOOT: FAULT PROBE'
port_require_marker 'ASTIA SPARC SUN4M BOOT: EXCEPTION type=0x00000009'
port_require_pattern '^trap: pc=0x[0-9a-f]{8} npc=0x[0-9a-f]{8} psr=0x[0-9a-f]{8} tbr=0x00005090$'
port_require_pattern '^fault: sfsr=0x[0-9a-f]{8} sfar=0x40000000$'
port_require_marker 'ASTIA SPARC SUN4M BOOT: EXCEPTION HALT'

port_pass
