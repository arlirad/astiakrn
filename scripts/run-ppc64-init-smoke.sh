#!/usr/bin/env bash
# ppc64 M2 smoke: boot the generic kernel with a cpio initrd carrying
# /sbin/init and assert that init is launched and reaped.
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
timeout_seconds="${ASTIA_PPC64_TIMEOUT:-$PORT_QEMU_TIMEOUT}"

die() { printf 'ppc64 init smoke: error: %s\n' "$*" >&2; exit 1; }

for tool in "$cmake_bin" "$qemu" clang cpio; do
    command -v "$tool" >/dev/null 2>&1 || die "required tool '$tool' is not available"
done

"$cmake_bin" -S "$root" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DARCH=ppc64 -DPLATFORM=pseries -DBOOT=pseries \
    -DASTIA_PPC64_GENERIC=ON -DASTIA_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Debug
"$cmake_bin" --build "$build" --target astiakrn --parallel

"$root/tests/integration/ppc64-init/build-init.sh"
initrd="$root/tests/integration/ppc64-init/initrd.cpio"
image="$build/src/astiakrn"
log="$build/qemu-init-smoke.log"

set +e
timeout "$timeout_seconds" "$qemu" \
    $PORT_QEMU_MACHINE -m "$PORT_QEMU_MEMORY" -nographic -monitor none \
    -kernel "$image" -initrd "$initrd" >"$log" 2>&1
status=$?
set -e
printf '%s\n' '--- QEMU serial output ---'
cat "$log"
printf '%s\n' '--- end QEMU serial output ---'
[[ "$status" -eq 0 || "$status" -eq 124 ]] || die "QEMU exited with status $status"
grep -Fq 'init launched pid=1' "$log" || die "init was not launched"
grep -Fq 'kernel-half child check=ok' "$log" || die "kernel-half propagation check failed"
grep -Eq 'init exited pid=1 status=23040' "$log" || die "init was not reaped"

# Negative: a TLS image larger than the ppc64 0x7000 thread-pointer bias must
# be rejected cleanly - never launched, and never overlapping the TCB into a
# Machine Check.
bigtls_initrd="$root/tests/integration/ppc64-init/initrd-bigtls.cpio"
bigtls_log="$build/qemu-init-bigtls.log"

set +e
timeout 45 "$qemu" \
    $PORT_QEMU_MACHINE -m "$PORT_QEMU_MEMORY" -nographic -monitor none \
    -kernel "$image" -initrd "$bigtls_initrd" >"$bigtls_log" 2>&1
bigtls_status=$?
set -e
[[ "$bigtls_status" -eq 0 || "$bigtls_status" -eq 124 ]] ||
    die "big-TLS QEMU exited with status $bigtls_status"
grep -Fq 'spawnve failed path=/sbin/init' "$bigtls_log" ||
    die "oversized TLS image was not rejected"
! grep -Fq 'init launched' "$bigtls_log" || die "oversized TLS image was launched"
! grep -Fq 'Machine Check' "$bigtls_log" || die "oversized TLS image caused a Machine Check"

printf 'ppc64 init smoke: PASS\n'
