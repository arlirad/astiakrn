#!/usr/bin/env bash
# i686 PC early-boot smoke test.
#
# Builds the self-contained bring-up image and boots it on QEMU's `pc`
# machine through the Multiboot1 loader, asserting the markers the stage
# prints: COM1 output, the flat GDT, the IDT, 32-bit paging, a PIT IRQ0
# delivered through the IDT and acknowledged through the 8259 pair, and the
# software-interrupt return path.
#
# Environment overrides: ASTIA_I686_KERNEL_BUILD (build dir), QEMU, READELF,
# CMAKE, ASTIA_I686_TIMEOUT (seconds).
set -Eeuo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"

PORT_ROOT="$root"
PORT_NAME="i686"
PORT_ARCH="i686"
PORT_PLATFORM="pc"
PORT_BOOT="pc"
PORT_TOOLCHAIN="${root}/cmake/toolchain-i686-pc.cmake"
PORT_BUILD_DIR="${ASTIA_I686_KERNEL_BUILD:-${root}/build/i686-pc}"
PORT_TARGET="astia_i686_bringup"
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_i686_bringup"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
. "${root}/scripts/port-qemu.sh"
port_qemu_load i686-pc || {
    echo "no QEMU recipe for i686-pc" >&2
    exit 2
}
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_QEMU_ARGS=($PORT_QEMU_MACHINE -m "$PORT_QEMU_MEMORY" -display none -monitor none
        -serial stdio -no-reboot -nic none)
PORT_READELF="${READELF:-readelf}"
PORT_TIMEOUT="${ASTIA_I686_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
PORT_CMAKE="${CMAKE:-cmake}"

# shellcheck source=port-smoke-common.sh
source "${root}/scripts/port-smoke-common.sh"

port_require_tools
port_configure
port_build

# ---- ELF contract ---------------------------------------------------------
header="$("$PORT_READELF" -h "$PORT_IMAGE")"
grep -q 'Class:.*ELF32' <<<"$header" || port_die "image is not ELF32"
grep -q 'Machine:.*Intel 80386' <<<"$header" || port_die "image is not i386"
grep -q 'Type:.*EXEC' <<<"$header" || port_die "image is not a static executable"

entry_address="$(awk '/Entry point address:/ { print $4 }' <<<"$header")"
[[ "$entry_address" =~ ^0x[0-9a-fA-F]+$ ]] ||
    port_die "cannot parse ELF entry point '$entry_address'"

load_addresses="$("$PORT_READELF" -lW "$PORT_IMAGE" | awk '$1 == "LOAD" { print $4 }')"
[[ -n "$load_addresses" ]] || port_die "image has no LOAD segments"
while IFS= read -r address; do
    [[ "$address" =~ ^0x[0-9a-fA-F]+$ ]] ||
        port_die "cannot parse LOAD address '$address'"
    (( address >= 0x00100000 )) ||
        port_die "LOAD segment $address overlaps the low memory area"
done <<<"$load_addresses"

# The Multiboot header must be in the first 8192 bytes of the file: the
# shared layout places .boot.header (which keeps .multiboot) at the image
# start, so check both the symbol address and the section's file offset.
(( 0x$(port_symbol_address multiboot_header) == 0x00100000 )) ||
    port_die "Multiboot header is not at the image start"

(( entry_address == 0x$(port_symbol_address _start) )) ||
    port_die "ELF entry point $entry_address is not _start"

header_address="$("$PORT_READELF" -SW "$PORT_IMAGE" |
    awk '$3 == ".boot.header" { print $5; exit }')"
header_offset="$("$PORT_READELF" -SW "$PORT_IMAGE" |
    awk '$3 == ".boot.header" { print $6; exit }')"
[[ "$header_address" =~ ^[0-9a-fA-F]+$ && "$header_offset" =~ ^[0-9a-fA-F]+$ ]] ||
    port_die "cannot find the .boot.header section"
(( 0x$header_address == 0x00100000 )) ||
    port_die ".boot.header is not at the image start"
(( 0x$header_offset < 0x2000 )) ||
    port_die ".boot.header starts at 0x$header_offset, outside the first 8192 bytes"

# ---- QEMU boot ------------------------------------------------------------
port_run_qemu

port_require_marker 'ASTIA I686 PC BOOT: EARLY STAGE'
port_require_pattern '^multiboot: magic=0x2badb002 info=0x[0-9a-f]{8}$'
port_require_pattern '^memory: lower=0x[0-9a-f]{8} upper=0x[0-9a-f]{8} top=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA I686 PC BOOT: GDT READY'
port_require_pattern '^gdt: base=0x[0-9a-f]{8} limit=0x[0-9a-f]{4} cs=0x0008$'
port_require_marker 'ASTIA I686 PC BOOT: IDT READY'
port_require_pattern '^idt: base=0x[0-9a-f]{8} limit=0x07ff$'
port_require_marker 'ASTIA I686 PC BOOT: PAGING ON'

paging_line="$(sed -nE 's/^paging: cr0=0x([0-9a-f]{8}) cr3=0x([0-9a-f]{8}) mapped=0x([0-9a-f]+)$/\1/p' \
    "$PORT_LOG" | head -n 1)"
[[ -n "$paging_line" ]] || port_die "paging diagnostic is missing or malformed"
# CR0.PG is bit 31, CR0.WP bit 16.
(( (0x$paging_line >> 31) & 1 == 1 )) || port_die "CR0.PG is not set"
(( (0x$paging_line >> 16) & 1 == 1 )) || port_die "CR0.WP is not set"

port_require_pattern '^pit: hz=0x00000064 divisor=0x[0-9a-f]{4}$'
port_require_marker 'ASTIA I686 PC BOOT: TIMER ARMED'
port_require_marker_count 'irq: timer=0x20 tick=0x00000001' 1
port_require_pattern '^irq: timer=0x20 tick=0x00000005$'
port_require_pattern '^timer: delivered=0x00000005$'
port_require_marker 'ASTIA I686 PC BOOT: TIMER TICK OK'
port_require_marker 'ASTIA I686 PC BOOT: INT PROBE'
port_require_pattern '^int: vector=0x42 eip=0x[0-9a-f]{8} cs=0x0008 eflags=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA I686 PC BOOT: INT DISPATCHED'
port_require_marker 'ASTIA I686 PC BOOT: INT RETURNED'
port_require_marker 'ASTIA I686 PC BOOT: HALT'

port_require_ordered \
    'ASTIA I686 PC BOOT: EARLY STAGE' \
    'ASTIA I686 PC BOOT: GDT READY' \
    'ASTIA I686 PC BOOT: IDT READY' \
    'ASTIA I686 PC BOOT: PAGING ON' \
    'ASTIA I686 PC BOOT: TIMER ARMED' \
    'irq: timer=0x20 tick=0x00000001' \
    'irq: timer=0x20 tick=0x00000005' \
    'ASTIA I686 PC BOOT: TIMER TICK OK' \
    'ASTIA I686 PC BOOT: INT PROBE' \
    'ASTIA I686 PC BOOT: INT DISPATCHED' \
    'ASTIA I686 PC BOOT: INT RETURNED' \
    'ASTIA I686 PC BOOT: HALT'

port_pass
