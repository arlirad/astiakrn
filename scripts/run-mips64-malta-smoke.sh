#!/usr/bin/env bash
# QEMU Malta MIPS64 bring-up smoke test.
#
# Builds astia_mips64_bringup with the MIPS64 clang/lld toolchain, checks the
# ELF shape and exception-vector alignment, boots it under
# qemu-system-mips64 $PORT_QEMU_MACHINE and asserts the early-boot, vector, timer and
# halt markers.
set -Eeuo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${root}/scripts/port-qemu.sh"
port_qemu_load mips64-malta || {
    echo "no QEMU recipe for mips64-malta" >&2
    exit 2
}

PORT_NAME=mips64
PORT_ARCH=mips64
PORT_PLATFORM=malta
PORT_BOOT=malta
PORT_ROOT="$root"
PORT_TOOLCHAIN="${root}/cmake/toolchain-mips64-malta.cmake"
PORT_BUILD_DIR="${ASTIA_MIPS64_KERNEL_BUILD:-${root}/build/malta-mips64}"
PORT_TARGET=astia_mips64_bringup
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_mips64_bringup"
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_READELF="${READELF:-readelf}"
PORT_TIMEOUT="${ASTIA_MIPS64_TIMEOUT:-$PORT_QEMU_TIMEOUT}"

# The Malta FPGA UART is serial_hd(2), so the first two serial ports stay
# unconnected and the third carries the console.  The stage parks in a WAIT
# loop after its final marker, so a timeout kill is the expected end.
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -cpu MIPS64R2-generic
    -m "$PORT_QEMU_MEMORY"
    -display none
    -vga none
    -monitor none
    -serial null
    -serial null
    -serial stdio
    -no-reboot
    -nic none
)

# shellcheck source=port-smoke-common.sh
source "${root}/scripts/port-smoke-common.sh"

port_require_tools
port_configure
port_build

header="$("$PORT_READELF" -h "$PORT_IMAGE")"

grep -q 'Class:.*ELF64' <<<"$header" ||
    port_die "image is not ELF64"
grep -q 'Data:.*big endian' <<<"$header" ||
    port_die "image is not big-endian"
grep -q 'Machine:.*MIPS' <<<"$header" ||
    port_die "image is not MIPS"
grep -q 'Type:.*EXEC' <<<"$header" ||
    port_die "image is not a static executable"

entry_address="$(awk '/Entry point address:/ { print $4 }' <<<"$header")"
[[ "$entry_address" == "0xffffffff80100000" ]] ||
    port_die "unexpected ELF entry point $entry_address"

symbol_address() {
    local symbol="$1"
    local value
    value="$("$PORT_READELF" -sW "$PORT_IMAGE" |
        awk -v name="$symbol" '$8 == name { print $2; exit }')"
    [[ "$value" =~ ^[0-9a-fA-F]+$ ]] ||
        port_die "symbol '$symbol' is missing from $PORT_IMAGE"
    printf '%s\n' "$value"
}

vector_table="$(symbol_address __vector_table)"
vector_table_value=$((0x${vector_table}))

(( (vector_table_value & 0xfff) == 0 )) ||
    port_die "vector table 0x$(printf '%x' "$vector_table_value") is not 4 KiB aligned"

port_run_qemu

port_require_marker 'ASTIA MIPS64 MALTA BOOT: EARLY STAGE'
port_require_pattern '^entry: a0=0x[0-9a-f]{8} a1=0x[0-9a-f]{16} a2=0x[0-9a-f]{16} a3=0x[0-9a-f]{8}$'
port_require_pattern '^cp0: status=0x[0-9a-f]{8} ebase=0x[0-9a-f]{8} vectors=0x[0-9a-f]{16}$'
port_require_marker 'ASTIA MIPS64 MALTA BOOT: EXCEPTION VECTORS'
port_require_pattern '^tlb: entries=0x[0-9a-f]{8} index=0x[0-9a-f]{8} va=0x10000000 pa=0x01000000 data=0x5a5aa5a5$'
port_require_marker 'ASTIA MIPS64 MALTA BOOT: TLB MAP OK'
port_require_pattern '^context: marker=0xc0de1234$'
port_require_marker 'ASTIA MIPS64 MALTA BOOT: CONTEXT SWITCH OK'
port_require_pattern '^swpage: root=0x[0-9a-f]{8} va=0x20000000 pa=0x02000000 flags=0x[0-9a-f]{2} unmap=0x[0-9a-f]{8} asid=0x[0-9a-f]{2}$'
port_require_marker 'ASTIA MIPS64 MALTA BOOT: SOFTWARE PAGE TABLE OK'
port_require_pattern '^pair: index=0x[0-9a-f]{8} even=0x03000000 odd=0x03001000 data=0x11223344,0xeeddccbb freed=0x00000001$'
port_require_marker 'ASTIA MIPS64 MALTA BOOT: TLB PAIR OK'
port_require_marker 'ASTIA MIPS64 MALTA BOOT: SYSCALL PROBE'
port_require_pattern '^syscall: epc=0x[0-9a-f]{16}$'
port_require_pattern '^syscall: returned v0=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA MIPS64 MALTA BOOT: SYSCALL RETURNED'
port_require_pattern '^timer: interval=0x[0-9a-f]{8} count=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA MIPS64 MALTA BOOT: TIMER ARMED'

for tick in 1 2 3 4 5; do
    port_require_pattern "^irq: timer=0x0000000${tick} count=0x[0-9a-f]{8}$"
done

port_require_pattern '^timer: delivered=0x00000005 count=0x[0-9a-f]{8}$'
port_require_marker 'ASTIA MIPS64 MALTA BOOT: TIMER TICK OK'

port_require_ordered \
    'ASTIA MIPS64 MALTA BOOT: EARLY STAGE' \
    'ASTIA MIPS64 MALTA BOOT: EXCEPTION VECTORS' \
    'ASTIA MIPS64 MALTA BOOT: TLB MAP OK' \
    'ASTIA MIPS64 MALTA BOOT: CONTEXT SWITCH OK' \
    'ASTIA MIPS64 MALTA BOOT: SOFTWARE PAGE TABLE OK' \
    'ASTIA MIPS64 MALTA BOOT: TLB PAIR OK' \
    'ASTIA MIPS64 MALTA BOOT: SYSCALL PROBE' \
    'ASTIA MIPS64 MALTA BOOT: SYSCALL RETURNED' \
    'ASTIA MIPS64 MALTA BOOT: TIMER ARMED' \
    'ASTIA MIPS64 MALTA BOOT: TIMER TICK OK'

# Optional generic-kernel userspace stage: set ASTIA_MIPS64_INITRD to an
# initrd image (for example /vid/vm/astia.mips64/initrd.cpio) and the script
# also builds astiakrn with ASTIA_MIPS64_GENERIC=ON and checks that init and
# daemond reach userspace.  Loongson-3A4000 is required: it exposes
# Config3.ULRI, without which user entry is refused.
initrd="${ASTIA_MIPS64_INITRD:-}"
fault_initrd="${ASTIA_MIPS64_FAULT_INITRD:-}"
fp_resume="${ASTIA_MIPS64_FP_RESUME:-0}"

if [[ -n "$initrd" || -n "$fault_initrd" || "$fp_resume" == "1" ]]; then
    generic_build="${PORT_BUILD_DIR}/generic"
    # Userspace boot is much slower than the bring-up stage under TCG.
    # The initrd stage runs a full userspace, not the bring-up budget: keep
    # its own 120 s default (the generic image boots in seconds but the
    # fault paths are slow under emulation).
    init_timeout="${ASTIA_MIPS64_INIT_TIMEOUT:-120}"

    "${PORT_CMAKE:-cmake}" -S "$PORT_ROOT" -B "$generic_build" \
        -DCMAKE_TOOLCHAIN_FILE="$PORT_TOOLCHAIN" \
        -DARCH=mips64 -DPLATFORM=malta -DBOOT=malta \
        -DASTIA_MIPS64_GENERIC=ON -DASTIA_BUILD_TESTS=OFF \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo
    "${PORT_CMAKE:-cmake}" --build "$generic_build" --target astiakrn --parallel

    generic_image="${generic_build}/src/astiakrn"
    [[ -f "$generic_image" ]] || port_die "generic build did not produce $generic_image"
fi

if [[ -n "$initrd" ]]; then
    [[ -f "$initrd" ]] || port_die "initrd not found: $initrd"

    generic_log="${PORT_BUILD_DIR}/qemu-init-smoke.log"

    set +e
    timeout "${init_timeout}" "$PORT_QEMU" $PORT_QEMU_MACHINE -cpu Loongson-3A4000 \
        -m "$PORT_QEMU_MEMORY" -display none -monitor none \
        -serial null -serial null -serial stdio \
        -no-reboot -nic none -initrd "$initrd" -kernel "$generic_image" >"$generic_log" 2>&1
    generic_status=$?
    set -e

    printf '%s\n' '--- generic init serial output ---'
    cat "$generic_log"
    printf '%s\n' '--- end generic init serial output ---'

    [[ "$generic_status" -eq 0 || "$generic_status" -eq 124 ]] ||
        port_die "generic QEMU exited with status $generic_status"

    sed -E 's/\x1b\[[0-9;]*m//g' <"$generic_log" >"${generic_log}.plain"
    grep -Fq 'init launched pid=1' "${generic_log}.plain" ||
        port_die "init was not launched"
    # The resident devfs is a big-endian ELF64 ET_REL module on MIPS64: this
    # line only appears after the module loader relocated and ran it.  The
    # builtin fallback logs "devfs builtin rc=0" instead.
    grep -Fq 'mod: devfs resident rc=0' "${generic_log}.plain" ||
        port_die "the resident devfs module did not load"
    grep -Fq 'daemond started' "${generic_log}.plain" ||
        port_die "daemond did not start"
fi

# Optional faulting-init stage: ASTIA_MIPS64_FAULT_INITRD points at an initrd
# whose /sbin/init faults on purpose (src/boot/malta/arch/mips64/fixtures/fault_init.S).
# The signal path must terminate it with a signal status instead of halting
# the machine.
if [[ -n "$fault_initrd" ]]; then
    [[ -f "$fault_initrd" ]] || port_die "fault initrd not found: $fault_initrd"

    fault_log="${PORT_BUILD_DIR}/qemu-fault-smoke.log"

    set +e
    timeout "${init_timeout}" "$PORT_QEMU" $PORT_QEMU_MACHINE -cpu Loongson-3A4000 \
        -m "$PORT_QEMU_MEMORY" -display none -monitor none \
        -serial null -serial null -serial stdio \
        -no-reboot -nic none -initrd "$fault_initrd" -kernel "$generic_image" >"$fault_log" 2>&1
    fault_status=$?
    set -e

    printf '%s\n' '--- faulting init serial output ---'
    cat "$fault_log"
    printf '%s\n' '--- end faulting init serial output ---'

    [[ "$fault_status" -eq 0 || "$fault_status" -eq 124 ]] ||
        port_die "fault QEMU exited with status $fault_status"

    sed -E 's/\x1b\[[0-9;]*m//g' <"$fault_log" >"${fault_log}.plain"
    # status=11 is the SIGSEGV wait status: the signal was delivered, not a
    # plain exit.
    grep -Fq 'init exited pid=1 status=11' "${fault_log}.plain" ||
        port_die "the faulting init was not reaped with SIGSEGV"
    if grep -Eq 'REFILL HALT|EXCEPTION HALT' "${fault_log}.plain"; then
        port_die "the kernel halted on the user fault instead of delivering a signal"
    fi
fi

# Optional FP-resume stage: the freestanding init parks on an AIO sleep (the
# idle context services the timer) and checks that the CP1 register file,
# FCSR and $gp come back from its own trap frame.  The payload is built from
# the tree, so this stage needs no external userspace image.
if [[ "$fp_resume" == "1" ]]; then
    fp_initrd="${PORT_BUILD_DIR}/fp-resume-initrd.cpio"
    fp_log="${PORT_BUILD_DIR}/qemu-fp-resume-smoke.log"

    ASTIA_INIT_SOURCE="${PORT_ROOT}/tests/mips64/fp_resume.c" \
        "${PORT_ROOT}/scripts/make-mips64-initrd.sh" "$fp_initrd"

    set +e
    timeout "${init_timeout}" "$PORT_QEMU" $PORT_QEMU_MACHINE -cpu Loongson-3A4000 \
        -m "$PORT_QEMU_MEMORY" -display none -monitor none \
        -serial null -serial null -serial stdio \
        -no-reboot -nic none -initrd "$fp_initrd" -kernel "$generic_image" >"$fp_log" 2>&1
    fp_status=$?
    set -e

    printf '%s\n' '--- FP-resume serial output ---'
    cat "$fp_log"
    printf '%s\n' '--- end FP-resume serial output ---'

    [[ "$fp_status" -eq 0 || "$fp_status" -eq 124 ]] ||
        port_die "FP-resume QEMU exited with status $fp_status"

    sed -E 's/\x1b\[[0-9;]*m//g' <"$fp_log" >"${fp_log}.plain"
    grep -Fq 'FPRESUME:ok' "${fp_log}.plain" ||
        port_die "the FP/gp state did not survive the parked resume"
    grep -Fq 'init exited pid=1 status=0' "${fp_log}.plain" ||
        port_die "the FP-resume init did not exit cleanly"
fi

port_pass
