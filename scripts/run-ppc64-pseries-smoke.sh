#!/usr/bin/env bash
# ppc64 pseries bring-up smoke test.
#
# Builds the bounded pseries stage with clang/ld.lld and boots it under
# qemu-system-ppc64.  The stage halts after its final marker, so the QEMU
# timeout exit status is expected; the marker assertions are the verification.
set -Eeuo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${root}/scripts/port-qemu.sh"
port_qemu_load ppc64-pseries || {
    echo "no QEMU recipe for ppc64-pseries" >&2
    exit 2
}

PORT_ROOT="$root"
PORT_NAME="ppc64"
PORT_ARCH="ppc64"
PORT_PLATFORM="pseries"
PORT_BOOT="pseries"
PORT_TOOLCHAIN="${root}/cmake/toolchain-ppc64-pseries.cmake"
PORT_BUILD_DIR="${ASTIA_PPC64_KERNEL_BUILD:-${root}/build/ppc64-pseries}"
PORT_TARGET="astia_ppc64_bringup"
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_ppc64_bringup"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -m "$PORT_QEMU_MEMORY"
    -nographic
    -monitor none
)
PORT_READELF="${READELF:-readelf}"
PORT_TIMEOUT="${ASTIA_PPC64_TIMEOUT:-$PORT_QEMU_TIMEOUT}"

# shellcheck source=port-smoke-common.sh
source "${root}/scripts/port-smoke-common.sh"

port_require_tools

port_configure
port_build

# The image must be a big-endian 64-bit PowerPC executable linked into the
# pseries load window; QEMU is given kernel-addr=0 so link == runtime.
header="$("$PORT_READELF" -h "$PORT_IMAGE")"
grep -q 'Class:.*ELF64' <<<"$header" || port_die "image is not ELF64"
grep -q 'Data:.*big endian' <<<"$header" || port_die "image is not big endian"
grep -q 'Machine:.*PowerPC64' <<<"$header" || port_die "image is not PowerPC64"
grep -q 'Type:.*EXEC' <<<"$header" || port_die "image is not a static executable"

entry_address="$(awk '/Entry point address:/ { print $4 }' <<<"$header")"
[[ "$entry_address" =~ ^0x[0-9a-fA-F]+$ ]] ||
    port_die "cannot parse ELF entry point '$entry_address'"
(( entry_address == 0x400000 )) ||
    port_die "unexpected ELF entry point $entry_address"

first_load="$("$PORT_READELF" -lW "$PORT_IMAGE" |
    awk '$1 == "LOAD" { print $4; exit }')"
[[ "$first_load" =~ ^0x[0-9a-fA-F]+$ ]] ||
    port_die "cannot parse first LOAD address '$first_load'"
(( first_load == 0x400000 )) ||
    port_die "first LOAD segment is $first_load, not 0x400000"

port_run_qemu

port_require_marker 'ASTIA PPC64 PSERIES BOOT: EARLY STAGE'
port_require_pattern \
    '^handoff: r3=0x[0-9a-f]{16} r4=0x[0-9a-f]{16} r5=0x[0-9a-f]{16} r6=0x[0-9a-f]{16} r7=0x[0-9a-f]{16}$'
port_require_pattern '^dtb: source=(of-client-interface|handoff-register)$'
port_require_pattern '^dtb: address=0x[0-9a-f]{16} size=0x[0-9a-f]{8}$'
port_require_pattern '^memory: base=0x[0-9a-f]{16} size=0x[0-9a-f]{16}$'
memory_total=0
memory_count=0
while IFS= read -r memory_size_hex; do
    memory_total=$((memory_total + 0x${memory_size_hex}))
    memory_count=$((memory_count + 1))
done < <(sed -nE 's/^memory: base=0x[0-9a-f]+ size=0x([0-9a-f]+)$/\1/p' \
    "$PORT_LOG")
(( memory_count > 0 && memory_total > 0 && memory_total <= 0x20000000 )) ||
    port_die "published memory ranges are outside the 512 MiB machine window"
port_require_marker 'chosen: stdout-path=/vdevice/vty@71000000'
port_require_pattern \
    '^console: kind=hvterm base=0x0{8}71000000 size=0x00000000 termno=0x0{8}71000000 reg-shift=0x0 reg-io-width=0x1$'
port_require_pattern \
    '^console: requested-termno=0x[0-9a-f]{16} active-termno=0x[0-9a-f]{16} backend=0x0 console: probe=(ok|fallback)$'
port_require_marker 'htab: shift=0x00000016 size=0x0000000000400000'
port_require_marker 'timebase: frequency=0x1e848000'
port_require_pattern '^rtas: base=0x[0-9a-f]{16} size=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA PPC64 PSERIES BOOT: HANDOFF OK'
port_require_pattern \
    '^mmu: range=0x0{16} end=0x[0-9a-f]{16} pages=0x[0-9a-f]{8} bytes=0x[0-9a-f]{8}$'
port_require_pattern \
    '^mmu: htab-shift=0x0{6}16 htab-size=0x0{10}400000 hash-mask=0x0{12}7fff vsid=0x0{12}1234$'
port_require_marker 'ASTIA PPC64 PSERIES BOOT: MMU ON'
port_require_pattern \
    '^mmu: msr-before=0x[0-9a-f]{16} msr-after=0x[0-9a-f]{12}3030 slb-esid=0x0000000008000000 slb-vsid=0x0000000001234400$'
port_require_pattern \
    '^mmu: alias-ea=0x0{8}10000000 source-value=0x[0-9a-f]{16} alias-value=0x[0-9a-f]{16}$'
awk '
    /^mmu: alias-ea=/ {
        found = 1
        split($0, fields, " ")
        source = fields[3]
        alias  = fields[4]
        sub("source-value=", "", source)
        sub("alias-value=", "", alias)
        if (source == alias && source != "0x0000000000000000")
            ok = 1
    }
    END { exit !(found && ok) }
' "$PORT_LOG" || port_die "translation alias did not read the same page"
port_require_marker 'ASTIA PPC64 PSERIES BOOT: TRANSLATION PROVEN'
port_require_pattern \
    '^mmu: ail-vector-ea=0xc000000000004000 real=0x0{16} image-pages=0x[0-9a-f]{8} slb-index=0x00000002 status=0x0{16}$'

for vector in '0x0000000000000300 data-storage' \
    '0x0000000000000380 data-segment' \
    '0x0000000000000400 instruction-storage' \
    '0x0000000000000480 instruction-segment' \
    '0x0000000000000500 external' \
    '0x0000000000000700 program' \
    '0x0000000000000900 decrementer'; do
    address="${vector%% *}"
    name="${vector##* }"
    port_require_pattern \
        "^vector: address=${address} original=0x[0-9a-f]{8} branch=0x[0-9a-f]{8} readback=0x[0-9a-f]{8} name=${name}$"
done
awk '
    /^vector: address=/ {
        split($0, fields, " ")
        branch   = fields[4]
        readback = fields[5]
        sub("branch=", "", branch)
        sub("readback=", "", readback)
        if (branch != readback)
            bad = 1
        seen++
    }
    END { exit !(seen == 7 && !bad) }
' "$PORT_LOG" || port_die "exception vector readback does not match the installed branch"
port_require_marker 'ASTIA PPC64 PSERIES BOOT: EXCEPTION VECTORS READY'
port_require_pattern \
    '^timer: interval=0x[0-9a-f]{8} budget=0x00000005 timebase=0x[0-9a-f]{16}$'
port_require_marker 'ASTIA PPC64 PSERIES BOOT: TIMER ARMED'
port_require_pattern \
    '^timer: msr-enabled=0x[0-9a-f]{16} dec=0x[0-9a-f]{8}$'
port_require_pattern \
    '^timer: delivered=0x00000005 timebase-after=0x[0-9a-f]{16} elapsed=0x[0-9a-f]{16}$'
interval_hex="$(sed -nE 's/^timer: interval=0x([0-9a-f]+) .*/\1/p' \
    "$PORT_LOG" | head -n 1)"
delivered_hex="$(sed -nE 's/^timer: delivered=0x([0-9a-f]+) .*/\1/p' \
    "$PORT_LOG" | head -n 1)"
elapsed_hex="$(sed -nE 's/^timer: delivered=.* elapsed=0x([0-9a-f]+)$/\1/p' \
    "$PORT_LOG" | head -n 1)"
[[ "$interval_hex" =~ ^[0-9a-f]+$ && "$delivered_hex" =~ ^[0-9a-f]+$ &&
    "$elapsed_hex" =~ ^[0-9a-f]+$ ]] ||
    port_die "cannot parse the timer window diagnostics"
interval=$((0x${interval_hex}))
delivered=$((0x${delivered_hex}))
elapsed=$((0x${elapsed_hex}))
(( interval > 0 )) || port_die "timer interval is zero"
(( delivered == 5 )) || port_die "handled $delivered timer ticks, expected 5"
(( elapsed >= interval * 4 && elapsed <= interval * 8 )) ||
    port_die "elapsed 0x$(printf '%x' "$elapsed") is outside the bounded timer window"
port_require_marker 'ASTIA PPC64 PSERIES BOOT: TIMER OK'
port_require_marker 'ASTIA PPC64 PSERIES BOOT: HALT'
port_require_ordered \
    'ASTIA PPC64 PSERIES BOOT: EARLY STAGE' \
    'ASTIA PPC64 PSERIES BOOT: HANDOFF OK' \
    'ASTIA PPC64 PSERIES BOOT: MMU ON' \
    'ASTIA PPC64 PSERIES BOOT: TRANSLATION PROVEN' \
    'ASTIA PPC64 PSERIES BOOT: EXCEPTION VECTORS READY' \
    'ASTIA PPC64 PSERIES BOOT: TIMER ARMED' \
    'ASTIA PPC64 PSERIES BOOT: TIMER OK' \
    'ASTIA PPC64 PSERIES BOOT: HALT'

port_pass
