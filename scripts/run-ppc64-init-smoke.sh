#!/usr/bin/env bash
# ppc64 M2 smoke: boot the generic kernel with a cpio initrd carrying
# /sbin/init and assert that init is launched and reaped.
set -Eeuo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
build="${ASTIA_PPC64_GENERIC_BUILD:-${root}/build/ppc64-generic}"
qemu="${QEMU:-qemu-system-ppc64}"
cmake_bin="${CMAKE:-cmake}"
toolchain="${root}/cmake/toolchain-ppc64-pseries.cmake"
timeout_seconds="${ASTIA_PPC64_TIMEOUT:-120}"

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
    -M pseries,kernel-addr=0 -m 512M -nographic -monitor none \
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
printf 'ppc64 init smoke: PASS\n'
