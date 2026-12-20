#!/usr/bin/env bash
# ppc64 pseries PCI smoke: boot the generic kernel with an rtl8139 attached
# and assert that the RTAS configuration backend enumerates it with readable
# BARs.  The stage halts after the PCI report (no initrd), so the QEMU timeout
# exit status is expected; the log assertions are the verification.
set -Eeuo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${root}/scripts/port-qemu.sh"
port_qemu_load ppc64-pseries || {
    echo "no QEMU recipe for ppc64-pseries" >&2
    exit 2
}

build="${ASTIA_PPC64_GENERIC_BUILD:-${root}/build/ppc64-generic}"
qemu="${QEMU:-$PORT_QEMU}"
cmake_bin="${CMAKE:-cmake}"
toolchain="${root}/cmake/toolchain-ppc64-pseries.cmake"
timeout_seconds="${ASTIA_PPC64_PCI_TIMEOUT:-30}"

die() { printf 'ppc64 pci smoke: error: %s\n' "$*" >&2; exit 1; }

for tool in "$cmake_bin" "$qemu"; do
    command -v "$tool" >/dev/null 2>&1 || die "required tool '$tool' is not available"
done

"$cmake_bin" -S "$root" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DARCH=ppc64 -DPLATFORM=pseries -DBOOT=pseries \
    -DASTIA_PPC64_GENERIC=ON -DASTIA_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Debug
"$cmake_bin" --build "$build" --target astiakrn --parallel

image="$build/src/astiakrn"
log="$build/qemu-pci-smoke.log"

set +e
timeout "$timeout_seconds" "$qemu" \
    $PORT_QEMU_MACHINE -m "$PORT_QEMU_MEMORY" -nographic -monitor none \
    -kernel "$image" \
    -netdev user,id=net0 -device rtl8139,netdev=net0 >"$log" 2>&1
status=$?
set -e

printf '%s\n' '--- QEMU serial output ---'
cat "$log"
printf '%s\n' '--- end QEMU serial output ---'

[[ "$status" -eq 0 || "$status" -eq 124 ]] || die "QEMU exited with status $status"

# The /rtas node carries the firmware size and tokens; the boot stage
# instantiates the image and reports its entry point.
grep -Eq '^rtas: base=0x[0-9a-f]{16} entry=0x[0-9a-f]{16} size=0x[0-9a-f]{8} read-token=0x[0-9a-f]{8} write-token=0x[0-9a-f]{8}$' \
    "$log" || die "RTAS was not instantiated from the device tree"
grep -Eq '^ppc64-init: pci-rtas entry=0x[0-9a-f]{16} buid=0x[0-9a-f]{16} bus=[0-9a-f]{4}\.\.[0-9a-f]{4} ranges=[0-9a-f]{4} status=ok$' \
    "$log" || die "the RTAS configuration backend was not published"
grep -Fq 'ppc64-init: pci mmio mapper registered' "$log" ||
    die "the PCI MMIO mapper was not registered"

# The host bridge is real: the rtl8139 function is enumerated and its BARs
# are readable through configuration space.
grep -aEq 'hw::pci: enumerated [1-9][0-9]* function' "$log" ||
    die "PCI enumeration found no functions"
grep -Eq '^ppc64-pci: [0-9a-f]{2}:[0-9a-f]{2}\.[0-7] vendor=0x10ec device=0x8139 ' \
    "$log" || die "the rtl8139 function was not enumerated"
awk '
    /^ppc64-pci: [0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]\.[0-7] / {
        rtl8139 = ($0 ~ /vendor=0x10ec device=0x8139/)
        next
    }
    rtl8139 && /^ppc64-pci:   bar[0-9] address=0x[0-9a-f]+ size=0x[0-9a-f]+ (io|mem)/ {
        found = 1
    }
    END { exit !found }
' "$log" || die "no BAR of the rtl8139 was readable"

# The rtl8139 driver claims its BAR through the ppc64 MMIO window and reads
# the controller.  If the kernel runs with MSR[SF] clear, the window address
# aliases to low RAM, the reset never completes and the probe fails.
grep -Fq 'rtl8139: probe ok' "$log" ||
    die "the rtl8139 driver did not attach through the MMIO window"

printf 'ppc64 pci smoke: PASS\n'
