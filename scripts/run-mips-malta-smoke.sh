#!/usr/bin/env bash
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load mips-malta || {
    echo "no QEMU recipe for mips-malta" >&2
    exit 2
}

PORT_NAME=mips
PORT_ARCH=mips
PORT_PLATFORM=malta
PORT_BOOT=malta
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-mips-malta.cmake"
PORT_BUILD_DIR="${ASTIA_MIPS_KERNEL_BUILD:-${PORT_ROOT}/build/mips-malta}"
PORT_TARGET=astia_mips_bringup
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_mips_bringup"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_READELF="${READELF:-mips64-linux-gnu-readelf}"
PORT_TIMEOUT="${ASTIA_MIPS_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -m "$PORT_QEMU_MEMORY"
    -display none
    -monitor none
    -serial null
    -serial null
    -serial stdio
    -no-reboot
)

# shellcheck source=port-smoke-common.sh
source "${PORT_ROOT}/scripts/port-smoke-common.sh"

port_require_tools
port_configure
port_build

header="$("$PORT_READELF" -h "$PORT_IMAGE")"
grep -q 'Class:.*ELF32' <<<"$header" || port_die "image is not ELF32"
grep -q 'Data:.*big endian' <<<"$header" || port_die "image is not big-endian"
grep -q 'Machine:.*MIPS' <<<"$header" || port_die "image is not MIPS"
grep -q 'Type:.*EXEC' <<<"$header" || port_die "image is not a static executable"

entry_address="$(awk '/Entry point address:/ { print $4 }' <<<"$header")"
[[ "$entry_address" =~ ^0x[0-9a-fA-F]+$ ]] ||
    port_die "cannot parse ELF entry point '$entry_address'"
(( entry_address == 0x80100000 )) ||
    port_die "unexpected ELF entry point $entry_address"

symbol_address() {
    local symbol="$1"
    local value
    # Do not exit awk early: readelf would take SIGPIPE and pipefail would
    # abort the smoke on a large symbol table.
    value="$("$PORT_READELF" -sW "$PORT_IMAGE" |
        awk -v name="$symbol" '$8 == name { found = $2 } END { print found }')"
    [[ "$value" =~ ^[0-9a-fA-F]+$ ]] ||
        port_die "symbol '$symbol' is missing from $PORT_IMAGE"
    printf '%s\n' "$value"
}

vector_address="$(symbol_address __mips_exception_vector)"
(( 0x${vector_address} == 0x80101180 )) ||
    port_die "exception vector is at 0x${vector_address}, expected 0x80101180"
refill_address="$(symbol_address __mips_tlb_refill_vector)"
(( 0x${refill_address} == 0x80101000 )) ||
    port_die "TLB refill vector is at 0x${refill_address}, expected 0x80101000"

# The architectural slots after the general vector are owned: a stub at each
# must keep a cache error or an IV interrupt out of the padding.
cache_address="$(symbol_address __mips_cache_error_vector)"
(( 0x${cache_address} == 0x80101200 )) ||
    port_die "cache error vector is at 0x${cache_address}, expected 0x80101200"
special_address="$(symbol_address __mips_special_interrupt_vector)"
(( 0x${special_address} == 0x80101280 )) ||
    port_die "special interrupt vector is at 0x${special_address}, expected 0x80101280"

# The fixed architectural slot after the general vector is 0x80 bytes; the
# frame body must live outside it so cache-error/IV slots stay intact.
vector_size="$("$PORT_READELF" -sW "$PORT_IMAGE" |
    awk -v name=__mips_exception_vector '$8 == name { found = $3 } END { print found }')"
[[ "$vector_size" =~ ^[0-9a-fA-F]+$ ]] ||
    port_die "cannot read the exception vector size"
(( 0x${vector_size} <= 0x80 )) ||
    port_die "exception vector is 0x${vector_size} bytes, expected <= 0x80"
handler_address="$(symbol_address __mips_exception_handler)"
(( 0x${handler_address} >= 0x80101300 )) ||
    port_die "exception handler 0x${handler_address} overlaps the fixed vector area"

port_run_qemu

port_require_marker 'ASTIA MIPS MALTA BOOT: EARLY STAGE'
port_require_pattern '^uart: base=0x[0-9a-f]{8} verified=1$'
port_require_pattern '^cp0: bev-cleared status=0x[0-9a-f]{8} cause=0x[0-9a-f]{8} ebase=0x80101000$'
port_require_marker 'ASTIA MIPS MALTA BOOT: TIMER ARMED'
port_require_marker 'ASTIA MIPS MALTA BOOT: TIMER TICK OK'

irq_count="$(grep -c '^irq: timer=' "$PORT_LOG" || true)"
[[ "$irq_count" -eq 5 ]] ||
    port_die "expected exactly 5 timer interrupt lines, found $irq_count"
for tick in 1 2 3 4 5; do
    port_require_pattern "^irq: timer=0x00000007 tick=0x0000000${tick} count=0x[0-9a-f]{8}$"
done

port_require_marker 'timer: delivered=0x00000005'
port_require_marker 'ASTIA MIPS MALTA BOOT: SYSCALL PROBE'
port_require_marker 'ASTIA MIPS MALTA BOOT: SYSCALL RETURNED'

first_irq_line="$(grep -m1 -E '^irq: timer=' "$PORT_LOG")"
last_irq_line="$(grep -E '^irq: timer=' "$PORT_LOG" | tail -n 1)"
syscall_exception_line="$(
    grep -m1 -E '^exception: code=0x00000008 epc=0x[0-9a-f]{8} cause=0x[0-9a-f]{8}$' \
        "$PORT_LOG"
)"
[[ -n "$syscall_exception_line" ]] ||
    port_die "missing syscall exception line"

port_require_ordered \
    'ASTIA MIPS MALTA BOOT: TIMER ARMED' \
    "$first_irq_line" \
    "$last_irq_line" \
    'ASTIA MIPS MALTA BOOT: TIMER TICK OK' \
    'ASTIA MIPS MALTA BOOT: SYSCALL PROBE' \
    "$syscall_exception_line" \
    'ASTIA MIPS MALTA BOOT: SYSCALL RETURNED'

port_pass
