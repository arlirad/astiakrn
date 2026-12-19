#!/usr/bin/env bash
# i686 exec-rollback smoke: boot the generic kernel with a cpio initrd whose
# /sbin/init execs a dynamic payload with a missing PT_INTERP.  The exec must
# fail with ENOEXEC and leave init running, so init exits with that errno; a
# kernel that kept the half-loaded address space would crash instead (#569).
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

die() { printf 'i686 init exec smoke: error: %s\n' "$*" >&2; exit 1; }

for tool in "$cmake_bin" "$qemu" clang cpio; do
    command -v "$tool" >/dev/null 2>&1 || die "required tool '$tool' is not available"
done

"$cmake_bin" -S "$root" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DARCH=i686 -DPLATFORM=pc -DBOOT=pc \
    -DASTIA_I686_GENERIC=ON -DASTIA_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Debug
"$cmake_bin" --build "$build" --target astiakrn --parallel

"$root/tests/integration/i686-init/build-exec-init.sh"
initrd="$root/tests/integration/i686-init/initrd-exec.cpio"
image="$build/src/astiakrn"
log="$build/qemu-init-exec-smoke.log"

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
# ENOEXEC (8) as init's exit code: the exec failed and init kept running.
grep -Eq 'init exited pid=1 status=2048' "$log" ||
    die "init did not survive the failed exec with ENOEXEC"
grep -Fq 'eip=0x00000000' "$log" && die "init resumed at address zero - #569 regressed"
printf 'i686 init exec smoke: PASS\n'
