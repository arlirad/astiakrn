#!/usr/bin/env bash
# i686 fault-path smoke: boot the generic kernel with a cpio initrd whose
# /sbin/init faults in ring 3, and assert the kernel terminates it instead of
# retrying the faulting instruction forever (issue #407).
#
# Environment overrides: ASTIA_I686_GENERIC_BUILD (build dir), QEMU, CMAKE,
# ASTIA_I686_TIMEOUT (seconds).
set -Eeuo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
build="${ASTIA_I686_GENERIC_BUILD:-${root}/build/i686-generic}"
. "$root/scripts/port-qemu.sh"
port_qemu_load i686-pc || {
    echo "no QEMU recipe for i686-pc" >&2
    exit 2
}
qemu="${QEMU:-$PORT_QEMU}"
cmake_bin="${CMAKE:-cmake}"
toolchain="${root}/cmake/toolchain-i686-pc.cmake"
timeout_seconds="${ASTIA_I686_TIMEOUT:-$PORT_QEMU_TIMEOUT}"

die() { printf 'i686 init fault smoke: error: %s\n' "$*" >&2; exit 1; }

for tool in "$cmake_bin" "$qemu" clang cpio; do
    command -v "$tool" >/dev/null 2>&1 || die "required tool '$tool' is not available"
done

"$cmake_bin" -S "$root" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DARCH=i686 -DPLATFORM=pc -DBOOT=pc \
    -DASTIA_I686_GENERIC=ON -DASTIA_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Debug
"$cmake_bin" --build "$build" --target astiakrn --parallel

"$root/tests/integration/i686-init/build-init.sh"
initrd="$root/tests/integration/i686-init/initrd.cpio"
image="$build/src/astiakrn"
log="$build/qemu-init-fault-smoke.log"

set +e
timeout "$timeout_seconds" "$qemu" \
    $PORT_QEMU_MACHINE -m "$PORT_QEMU_MEMORY" -display none -monitor none -serial stdio -no-reboot \
    -kernel "$image" -initrd "$initrd" >"$log" 2>&1
status=$?
set -e
printf '%s\n' '--- QEMU serial output ---'
cat "$log"
printf '%s\n' '--- end QEMU serial output ---'
[[ "$status" -eq 0 || "$status" -eq 124 ]] || die "QEMU exited with status $status"
grep -Fq 'init launched pid=1' "$log" || die "init was not launched"
grep -Eq 'init exited pid=1 status=11' "$log" ||
    die "faulting init was not terminated with SIGSEGV"
faults="$(grep -c 'page fault' "$log" || true)"
[[ "$faults" -le 2 ]] || die "the fault was retried $faults times - #407 regressed"
printf 'i686 init fault smoke: PASS\n'
