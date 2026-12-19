#!/usr/bin/env bash
# i686 ring-3 signal-frame smoke: boot the generic kernel with a cpio initrd
# whose /sbin/init installs a SIGSEGV handler with a restorer, faults, and
# returns through SYS_SIGRETURN; then it delivers SIGUSR1 to itself and
# returns through the int 0x80 signal image the same way.  The handlers
# rewrite the saved context's eip and eax; the final done label exits with
# the marker.  The kernel's reap line "init exited pid=1 status=17408"
# (0x44 << 8) proves handler entry with the cdecl argument layout and a
# completed sigreturn on both paths (#407, M5).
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

die() { printf 'i686 init sigreturn smoke: error: %s\n' "$*" >&2; exit 1; }

for tool in "$cmake_bin" "$qemu" clang cpio; do
    command -v "$tool" >/dev/null 2>&1 || die "required tool '$tool' is not available"
done

"$cmake_bin" -S "$root" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DARCH=i686 -DPLATFORM=pc -DBOOT=pc \
    -DASTIA_I686_GENERIC=ON -DASTIA_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Debug
"$cmake_bin" --build "$build" --target astiakrn --parallel

"$root/tests/integration/i686-init/build-sigreturn-init.sh"
initrd="$root/tests/integration/i686-init/initrd-sigreturn.cpio"
image="$build/src/astiakrn"
log="$build/qemu-init-sigreturn-smoke.log"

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
# The handlers restored eax = 0x44; a normal exit status is encoded << 8.
grep -Eq 'init exited pid=1 status=17408' "$log" ||
    die "handler/sigreturn did not resume the rewritten context with the marker"
# One deliberate fault starts the chain; the fork phase adds one CoW
# write fault in the child.  Anything else (a fault on the FP area, a
# retried fault) would push the count higher.
faults="$(grep -c 'page fault' "$log" || true)"
[[ "$faults" -le 2 ]] || die "expected at most two page faults, saw $faults"
grep -q 'page fault: cr2=0xdeadbe00' "$log" ||
    die "the deliberate fault is missing"
# The child inherited st0 = 1.0 and exited 0x48; the parent folded that
# into its marker.
grep -Eq 'user thread exit pid=[0-9]+ tid=[0-9]+ status=72' "$log" ||
    die "the forked child did not inherit the FP state"
printf 'i686 init sigreturn smoke: PASS\n'
