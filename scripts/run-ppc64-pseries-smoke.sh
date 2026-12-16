#!/usr/bin/env bash
# ppc64 pseries bring-up smoke test.
#
# Builds the bounded pseries stage with clang/ld.lld and boots it under
# qemu-system-ppc64.  The stage halts after its final marker, so the QEMU
# timeout exit status is expected; the marker assertions are the verification.
set -Eeuo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"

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
PORT_QEMU="${QEMU:-qemu-system-ppc64}"
PORT_QEMU_ARGS=(
    -M pseries,kernel-addr=0
    -m 512M
    -nographic
    -monitor none
)
PORT_READELF="${READELF:-readelf}"
PORT_TIMEOUT="${ASTIA_PPC64_PSERIES_TIMEOUT:-20}"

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
port_require_pattern '^memory: base=0x0{16} size=0x0000000020000000$'
port_require_marker 'chosen: stdout-path=/vdevice/vty@71000000'
port_require_pattern \
    '^console: kind=hvterm base=0x0{8}71000000 size=0x00000000 termno=0x0{8}71000000 reg-shift=0x0 reg-io-width=0x1$'
port_require_pattern \
    '^console: requested-termno=0x[0-9a-f]{16} active-termno=0x[0-9a-f]{16} console: probe=(ok|fallback)$'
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
port_require_ordered \
    'ASTIA PPC64 PSERIES BOOT: EARLY STAGE' \
    'ASTIA PPC64 PSERIES BOOT: HANDOFF OK' \
    'ASTIA PPC64 PSERIES BOOT: MMU ON' \
    'ASTIA PPC64 PSERIES BOOT: TRANSLATION PROVEN'

port_pass
