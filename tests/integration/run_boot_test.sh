#!/bin/sh
# Boot the kernel under QEMU's isa-debug-exit device and translate QEMU's exit
# status into an ordinary pass/fail for CTest.
#
#   usage: run_boot_test.sh <qemu-system-x86_64> <kernel.elf> [initrd] [pattern...]
#
# When <initrd> is given it is passed as -initrd, which QEMU's PVH direct boot
# path places in the boot module list. Every pattern given must appear in the
# serial log for the run to count as a pass.
#
# The kernel writes 0 to port 0x501 when its self-tests pass and 1 when they
# fail. isa-debug-exit maps a written value v to exit status (v << 1) | 1, so a
# successful boot ends with status 1 and a failing one with status 3.

set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$script_dir/qemu_timeout.sh"

if [ "$#" -lt 3 ]; then
    echo "usage: $0 QEMU KERNEL [INITRD] [PATTERN...]" >&2
    exit 2
fi

qemu=$1
kernel=$2
initrd=$3
# CTest grants these tests a 300s budget.  The shared deadline helper keeps
# the internal deadline strictly below it so a stalled guest still gets its
# serial log printed instead of being SIGKILLed mid-report.  The required
# markers and exit status are unchanged.
qemu_timeout_seconds=$(boot_timeout_seconds)
expected_qemu_status=${ASTIA_EXPECT_QEMU_STATUS:-1}
require_selftest=${ASTIA_REQUIRE_SELFTEST:-1}
forbidden_pattern=${ASTIA_FORBID_PATTERN:-}
once_pattern=${ASTIA_EXPECT_ONCE_PATTERN:-}
once_regex=${ASTIA_EXPECT_ONCE_REGEX:-}
expected_timeout=${ASTIA_EXPECT_TIMEOUT:-0}
shift 3    # everything left in "$@" is a required log pattern

log=${TMPDIR:-/tmp}/astia_boot_$$.log
# A failed boot keeps its serial log inside the build tree so the CI job can
# upload it.  The kernel's own records carry a monotonic timestamp; this file
# is the only record of what the guest did before the harness gave up.
artifact_dir=${ASTIA_BOOT_ARTIFACT_DIR:-.}
artifact_log=$artifact_dir/astia_boot_serial_$$.log

cleanup() {
    status=$?
    if [ "$status" -ne 0 ] && [ -f "$log" ]; then
        mkdir -p "$artifact_dir" 2>/dev/null || true
        if cp "$log" "$artifact_log" 2>/dev/null; then
            echo "run_boot_test: serial log saved to $artifact_log" >&2
        fi
    fi
    rm -f "$log"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

smp_args=
if [ -n "${ASTIA_QEMU_SMP:-}" ]; then
    smp_args="-smp $ASTIA_QEMU_SMP"
fi
machine_args=
if [ -n "${ASTIA_QEMU_MACHINE:-}" ]; then
    machine_args="-machine $ASTIA_QEMU_MACHINE"
fi

# QEMU deliberately exits nonzero through isa-debug-exit, so capture that
# status explicitly instead of letting `set -e` hide the diagnostic log.
set +e

# The invocation is written out per branch rather than assembled with
# `set --`, because "$@" carries the patterns across this point.
if [ -n "$initrd" ]; then
    timeout "$qemu_timeout_seconds" "$qemu" $machine_args $smp_args -kernel "$kernel" -initrd "$initrd" \
        -serial "file:$log" \
        -display none \
        -monitor none \
        -device isa-debug-exit \
        -no-reboot
else
    timeout "$qemu_timeout_seconds" "$qemu" $machine_args $smp_args -kernel "$kernel" \
        -serial "file:$log" \
        -display none \
        -monitor none \
        -device isa-debug-exit \
        -no-reboot
fi
status=$?
set -e

# A resident PID 1 never exits, so the kernel never reaches its selftest
# marker.  ASTIA_EXPECT_TIMEOUT=1 turns the bounded QEMU timeout into the
# expected outcome while the pattern checks below still have to hold.
if [ "$status" -eq 124 ] && [ "$expected_timeout" -ne 1 ]; then
    echo "run_boot_test: qemu exceeded ${qemu_timeout_seconds}s internal timeout" >&2
    if [ -f "$log" ]; then
        cat "$log"
    fi
    echo "run_boot_test: kernel boot test failed (qemu status $status)" >&2
    exit 1
fi

if [ -f "$log" ]; then
    cat "$log"
fi

accepted=0
if [ "$status" -eq "$expected_qemu_status" ] && {
    [ "$require_selftest" -eq 0 ] || grep -q "core: selftest ok" "$log"
}; then
    accepted=1
fi
if [ "$status" -eq 124 ] && [ "$expected_timeout" -eq 1 ]; then
    accepted=1
fi

if [ "$accepted" -eq 1 ]; then
    for pattern in "$@"; do
        if ! grep -qF "$pattern" "$log"; then
            echo "run_boot_test: expected output not found: $pattern" >&2
            echo "run_boot_test: kernel boot test failed (qemu status $status)" >&2
            exit 1
        fi
    done
    if [ -n "$once_pattern" ]; then
        count=$(grep -cF "$once_pattern" "$log" || true)
        if [ "$count" -ne 1 ]; then
            echo "run_boot_test: expected exactly one occurrence of: $once_pattern (found $count)" >&2
            echo "run_boot_test: kernel boot test failed (qemu status $status)" >&2
            exit 1
        fi
    fi
    if [ -n "$once_regex" ]; then
        count=$(grep -cE "$once_regex" "$log" || true)
        if [ "$count" -ne 1 ]; then
            echo "run_boot_test: expected exactly one match for: $once_regex (found $count)" >&2
            echo "run_boot_test: kernel boot test failed (qemu status $status)" >&2
            exit 1
        fi
    fi
    if [ -n "$forbidden_pattern" ] && grep -qF "$forbidden_pattern" "$log"; then
        echo "run_boot_test: forbidden output found: $forbidden_pattern" >&2
        echo "run_boot_test: kernel boot test failed (qemu status $status)" >&2
        exit 1
    fi
    exit 0
fi

echo "run_boot_test: kernel boot test failed (qemu status $status)" >&2
exit 1
