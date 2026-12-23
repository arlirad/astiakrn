#!/usr/bin/env bash
# Boot the generic AArch64 kernel into a freestanding FP-context fixture.
#
# The fixture keeps values live in an FPSIMD register across a thread switch
# and across fork, and checks each side sees its own value afterwards.  It is
# the oracle for the FPSIMD save/restore in the AArch64 context switch: run
# against a kernel without the save and it exits with a distinct failure code.
#
# QEMU treats an ELF -kernel image as bare metal, so the initrd is declared by
# a patched DTB and loaded through -device loader, exactly like the generic
# userspace smoke.  The run is single-hart so the schedule around the checks is
# deterministic.
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"

PORT_NAME=aarch64-fp
PORT_ARCH=aarch64
PORT_PLATFORM=virt
PORT_BOOT=virt
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-aarch64-virt.cmake"
PORT_BUILD_DIR="${PORT_ROOT}/build/aarch64-fp"
PORT_TARGET=astiakrn
PORT_LOG="${PORT_BUILD_DIR}/qemu-smoke.log"
PORT_READELF="${READELF:-readelf}"
PORT_QEMU="${QEMU:-qemu-system-aarch64}"
PORT_TIMEOUT="${ASTIA_AARCH64_FP_TIMEOUT:-60}"
PORT_CMAKE="${CMAKE:-cmake}"
PORT_CMAKE_GENERATOR=Ninja
PORT_CMAKE_ARGS=(-DASTIA_AARCH64_GENERIC=ON)
PORT_QEMU_ARGS=()
PORT_PASS_MESSAGE='aarch64 FP context smoke: ok'
PORT_QEMU_STRICT_EXIT=0

cross_cc="${AARCH64_CC:-aarch64-linux-gnu-gcc}"
dtc_bin="${DTC:-dtc}"
initrd_address=0x48000000

# shellcheck source=port-smoke-common.sh
source "${PORT_ROOT}/scripts/port-smoke-common.sh"

. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load aarch64-virt || port_die "no QEMU recipe for aarch64-virt"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_TIMEOUT="${ASTIA_AARCH64_FP_TIMEOUT:-$PORT_QEMU_TIMEOUT}"

PORT_IMAGE="${PORT_BUILD_DIR}/src/astiakrn"

port_require_tools
for tool in "$cross_cc" "$dtc_bin" cpio; do
    command -v "$tool" >/dev/null 2>&1 ||
        port_die "required tool '$tool' is not available"
done

port_configure
port_build

port_require_elf_class ELF64

work="$(mktemp -d)"
trap 'status=$?; if [[ $status -ne 0 && -f "$work/serial.log" ]]; then cp "$work/serial.log" "$PORT_BUILD_DIR/fp-failure.log"; fi; rm -rf "$work"' EXIT

mkdir -p "$work/root/sbin" "$work/root/dev" "$work/root/tmp"

cat >"$work/init.c" <<'EOF'
// Freestanding AArch64 FP-context fixture for astiakrn.
//
// Covers three axes of #897/#1263:
//   - a thread switch: a value live in d8 must survive yield() into another
//     thread and back, and the worker's own d8 must survive its yield.
//   - fork inheritance: the child must start from the parent's FP image.
//   - signal delivery: the handler clobbers d8, sigreturn must reinstall the
//     interrupted FPSIMD image.
//
// Exit status is 42 when every check passes, a distinct small code otherwise:
//   1 main d8 lost across a thread switch
//   2 worker d8 lost across a thread switch
//   3 child did not inherit d8 across fork
//   4 child exited with a failure status
//   5 parent d8 lost across a switch
//   6 d8 not restored from the signal context (handler rewrote q8 to 7.5)
//  10/11/12 thread/fork/waitpid failed
//  13/14 sigaction/kill failed

#include <astia/api/syscalls.h>

static unsigned char thread_stack[16384] __attribute__((aligned(16)));
static volatile int worker_status;

static void worker(void* argument) {
    (void) argument;

    register double keep __asm__("d8") = 2.5;

    __asm__ volatile("" : "+w"(keep));
    astia_yield();
    __asm__ volatile("" : "+w"(keep));

    worker_status = keep == 2.5 ? 1 : -1;
    astia_thread_exit(0);
}

// The handler is bare assembly so no compiler prologue can save d8 behind the
// test's back.  It records the context pointer (x2), clobbers the live d8 with
// 4.5, and rewrites the q8 image saved in the signal context with 7.5: only a
// real signal-frame restore can bring 7.5 back (an indirect restore would
// return the interrupted 5.5, and doing nothing returns the restorer's 6.5).
static volatile unsigned long long signal_context_address
    __attribute__((used));

__asm__(
    ".global fp_signal_handler\n"
    "fp_signal_handler:\n"
    "    adrp x9, signal_context_address\n"
    "    str x2, [x9, #:lo12:signal_context_address]\n"
    "    movz x9, #0x4012, lsl #48\n"  // 4.5: clobber the live d8
    "    fmov d8, x9\n"
    "    movz x9, #0x401e, lsl #48\n"  // 7.5: rewrite saved q8
    "    str x9, [x2, #0x160]\n"
    "    str xzr, [x2, #0x168]\n"
    "    ret\n");

extern void fp_signal_handler(void);

// The kernel puts the restorer in LR when it enters the handler, so this runs
// on handler return and forwards the saved context pointer to sigreturn.
static void fp_signal_restorer(void) {
    register long x0 __asm__("x0") = (long) signal_context_address;
    register long x8 __asm__("x8") = SYS_SIGRETURN;

    __asm__ volatile("movz x9, #0x401a, lsl #48; fmov d8, x9" ::: "x9"); // 6.5
    __asm__ volatile("svc #0" : : "r"(x0), "r"(x8) : "memory");
}

void _start(void) {
    register double main_keep __asm__("d8") = 1.5;

    __asm__ volatile("" : "+w"(main_keep));

    const long thread =
        astia_thread_create(worker, thread_stack + sizeof thread_stack, 0);
    if (thread < 0)
        astia_exit(10);

    while (worker_status == 0)
        astia_yield();

    __asm__ volatile("" : "+w"(main_keep));

    if (worker_status != 1)
        astia_exit(2);
    if (main_keep != 1.5)
        astia_exit(1);

    register double fork_keep __asm__("d8") = 3.5;
    __asm__ volatile("" : "+w"(fork_keep));

    const long child = astia_fork();

    if (child == 0) {
        // Force a switch away and back before checking: a child context
        // that did not inherit the FP image comes back zeroed here.
        astia_yield();
        __asm__ volatile("" : "+w"(fork_keep));
        astia_exit(fork_keep == 3.5 ? 0 : 3);
    }

    if (child < 0)
        astia_exit(11);

    // Clobber d8 in the parent, let the child run, and require the parent's
    // own image back (the child must not leak its file into this context).
    {
        register double clobber __asm__("d8") = 4.5;

        __asm__ volatile("" : "+w"(clobber));
        astia_yield();
        __asm__ volatile("" : "+w"(clobber));

        if (clobber != 4.5)
            astia_exit(5);
    }

    int status = 0;

    if (astia_waitpid((int) child, &status) < 0)
        astia_exit(12);
    if (((status >> 8) & 0xff) != 0)
        astia_exit(4);

    // Signal delivery: sigreturn must reinstall the FPSIMD image from the
    // signal context, including a handler rewrite of it.
    astia_sigaction_t action = {0};

    action.handler  = (uintptr_t) fp_signal_handler;
    action.restorer = (uintptr_t) fp_signal_restorer;

    if (astia_sigaction(10 /* SIGUSR1 */, &action, 0) < 0)
        astia_exit(13);

    register double signal_keep __asm__("d8") = 5.5;

    __asm__ volatile("" : "+w"(signal_keep));

    if (astia_kill((int) astia_getpid(), 10) < 0)
        astia_exit(14);

    __asm__ volatile("" : "+w"(signal_keep));

    if (signal_context_address == 0)
        astia_exit(15);
    if (signal_keep != 7.5)
        astia_exit(6);

    astia_exit(42);
}
EOF

# Default ld places a tiny writable segment at a non-page-aligned vaddr
# (e.g. 0x50001ff0); the kernel's ELF loader then fails the spawn with
# ENOMEM.  Explicit PHDRS keep both segments page-aligned.
cat >"$work/init.ld" <<'LD'
ENTRY(_start)
PHDRS
{
    text PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}
SECTIONS
{
    . = 0x50000000;
    .text : { *(.text .text.*) } :text
    .rodata : { *(.rodata .rodata.*) } :text
    . = ALIGN(0x1000);
    .data : { *(.data .data.*) } :data
    .bss : { *(.bss .bss.*) *(COMMON) } :data
}
LD

"$cross_cc" -nostdlib -static -no-pie -ffreestanding -fno-builtin \
    -fno-stack-protector -O2 \
    -I"${PORT_ROOT}/include" -I"${PORT_ROOT}/include/arch/aarch64" \
    -Wl,-T,"$work/init.ld" -Wl,-z,max-page-size=4096 \
    -o "$work/root/sbin/init" "$work/init.c"

(
    cd "$work/root"
    find . -print | cpio -o --format=newc --quiet >"$work/initrd.cpio"
)

initrd_size="$(wc -c <"$work/initrd.cpio")"
initrd_end="$(printf '0x%x' $((initrd_address + initrd_size)))"

# Start from QEMU's own DTB so the memory/GIC/console nodes match the machine
# configuration, then declare the initrd the loader device places.
"$PORT_QEMU" \
    -machine "virt,secure=off,virtualization=off,gic-version=3,dumpdtb=$work/base.dtb" \
    -cpu cortex-a57 -m 256M -smp 1 -display none -monitor none -nic none
"$dtc_bin" -I dtb -O dts -o "$work/base.dts" "$work/base.dtb" 2>/dev/null

python3 - "$work/base.dts" "$initrd_address" "$initrd_end" <<'PY'
import sys
from pathlib import Path

path, start, end = sys.argv[1], sys.argv[2], sys.argv[3]
text = Path(path).read_text()
at = text.find("chosen {")
if at < 0:
    raise SystemExit("QEMU DTB has no /chosen node")
at = text.find("\n", at) + 1
props = (
    f"\t\tlinux,initrd-start = <0x0 {start}>;\n"
    f"\t\tlinux,initrd-end = <0x0 {end}>;\n"
)
Path(path).write_text(text[:at] + props + text[at:])
PY
"$dtc_bin" -I dts -O dtb -o "$work/initrd.dtb" "$work/base.dts" >/dev/null 2>&1

PORT_LOG="$work/serial.log"
PORT_QEMU_OUTPUT="$work/qemu.log"
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -cpu cortex-a57 -m "$PORT_QEMU_MEMORY" -smp 1
    -display none -monitor none -serial "file:$work/serial.log"
    -no-reboot -nic none
    -dtb "$work/initrd.dtb"
    -device "loader,file=$work/initrd.cpio,addr=$initrd_address,force-raw=on"
)

port_run_qemu

port_require_pattern 'init launched pid=1'
# 42 << 8: every FP-context check passed.
port_require_pattern 'init exited pid=1 status=10752'

port_pass
