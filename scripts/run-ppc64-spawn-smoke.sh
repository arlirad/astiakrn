#!/usr/bin/env bash
# ppc64 concurrent-spawn smoke.
#
# Builds the generic pseries kernel with the spawn-loop init step compiled in,
# then boots it on a two-CPU pseries machine.  The step spawns three kernel
# threads per round, lets them yield across each other and checks that every
# live thread owns a distinct context, that its magic/generation stay stable
# and that a stack canary survives every yield.  The kernel keeps running
# afterwards (and, like the init smoke, ends in the expected post-init panic),
# so the marker assertions - not the QEMU exit status - are the verification.
set -Eeuo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"

. "${root}/scripts/port-qemu.sh"
port_qemu_load ppc64-pseries || {
    echo "no QEMU recipe for ppc64-pseries" >&2
    exit 2
}

build="${ASTIA_PPC64_SPAWN_BUILD:-${root}/build/ppc64-spawn-smoke}"
qemu="${QEMU:-$PORT_QEMU}"
cmake_bin="${CMAKE:-cmake}"
toolchain="${root}/cmake/toolchain-ppc64-pseries.cmake"
timeout_seconds="${ASTIA_PPC64_TIMEOUT:-$PORT_QEMU_TIMEOUT}"

die() { printf 'ppc64 spawn smoke: error: %s\n' "$*" >&2; exit 1; }

for tool in "$cmake_bin" "$qemu" clang cpio; do
    command -v "$tool" >/dev/null 2>&1 || die "required tool '$tool' is not available"
done

"$cmake_bin" -S "$root" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DARCH=ppc64 -DPLATFORM=pseries -DBOOT=pseries \
    -DASTIA_PPC64_GENERIC=ON -DASTIA_PPC64_SPAWN_SMOKE=ON \
    -DASTIA_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Debug
"$cmake_bin" --build "$build" --target astiakrn --parallel

"$root/tests/integration/ppc64-init/build-init.sh"
initrd="$root/tests/integration/ppc64-init/initrd.cpio"
image="$build/src/astiakrn"
log="$build/qemu-spawn-smoke.log"

set +e
timeout "$timeout_seconds" "$qemu" \
    $PORT_QEMU_MACHINE -smp 2 -m "$PORT_QEMU_MEMORY" -nographic -monitor none \
    -kernel "$image" -initrd "$initrd" >"$log" 2>&1
status=$?
set -e
printf '%s\n' '--- QEMU serial output (spawn smoke lines) ---'
grep -E 'spawn-smoke|Machine Check|PANIC' "$log" || true
printf '%s\n' '--- end QEMU serial output ---'
[[ "$status" -eq 0 || "$status" -eq 124 ]] || die "QEMU exited with status $status"
grep -Fq 'ppc64-spawn-smoke: PASS canaries=ok contexts-unique=ok' "$log" ||
    die "spawn smoke did not pass"
! grep -Fq 'ppc64-spawn-smoke: FAIL' "$log" || die "spawn smoke reported a failure"
! grep -Fq 'Machine Check' "$log" || die "spawn smoke caused a Machine Check"

unique="$(sed -nE 's/^ppc64-spawn-smoke: unique-contexts=0*([0-9a-f]+)$/\1/p' "$log")"
[[ -n "$unique" && "$unique" != "0" ]] || die "no unique contexts were recorded"

printf 'ppc64 spawn smoke: PASS (unique-contexts=0x%s)\n' "$unique"
