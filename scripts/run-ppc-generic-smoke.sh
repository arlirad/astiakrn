#!/usr/bin/env bash
# Boot the generic ppc32 kernel on QEMU ppce500 into a freestanding /sbin/init
# running in user mode, twice:
#   - with a SIGSEGV handler installed: a bad load is delivered to the handler,
#     which writes its own line and exits 66;
#   - without one: a bad load from an unmapped stack is terminated by the
#     default action (status 11), which also proves the kernel switched to its
#     own stack first.
# The kernel reaps pid 1 and panics with "init terminated" by design, so the
# marker assertions are the verification.
#
# QEMU's ppce500 machine publishes -initrd through /chosen/linux,initrd-start
# and linux,initrd-end, which is exactly the handoff the FDT parser consumes;
# no patched DTB or loader device is needed.  The initrd lives at 64 MiB, below
# the kernel's 96 MiB heap window.
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"

PORT_NAME=ppc-generic
PORT_ARCH=ppc
PORT_PLATFORM=e500
PORT_BOOT=virt
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-ppc-e500.cmake"
PORT_BUILD_DIR="${ASTIA_PPC_KERNEL_BUILD:-${PORT_ROOT}/build/ppc-generic}"
PORT_TARGET=astiakrn
PORT_IMAGE="${PORT_BUILD_DIR}/src/astiakrn"
PORT_READELF="${READELF:-readelf}"
PORT_QEMU="${QEMU:-qemu-system-ppc}"
PORT_TIMEOUT="${ASTIA_PPC_TIMEOUT:-30}"
PORT_CMAKE="${CMAKE:-cmake}"
PORT_CMAKE_GENERATOR=Ninja
PORT_CMAKE_ARGS=(-DASTIA_PPC_GENERIC=ON)
PORT_QEMU_ARGS=(
    -M ppce500
    -m 128M
    -display none
    -monitor none
    -no-reboot
    -nic none
)
PORT_PASS_MESSAGE='ppc generic userspace smoke: ok'
PORT_QEMU_STRICT_EXIT=0

# shellcheck source=port-smoke-common.sh
source "${PORT_ROOT}/scripts/port-smoke-common.sh"

port_require_tools
for tool in clang cpio; do
    command -v "$tool" >/dev/null 2>&1 ||
        port_die "required tool '$tool' is not available"
done

port_configure
port_build

port_require_elf_class ELF32
port_require_elf_machine PowerPC
port_require_elf_type EXEC

work="$PORT_BUILD_DIR/ppc-generic-smoke"
rm -rf "$work"
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT

# Minimal freestanding init, no libc.  _start forwards the kernel's initial
# stack (argc at 0(r1)) to init_main.  Syscalls use the ppc32 EABI trap:
# r0 = number, r3..r8 = arguments, result in r3.
cat >"$work/init.S" <<'EOF'
    .text
    .globl _start
    .type _start, @function
_start:
    mr   3, 1
    stwu 1, -32(1)
    bl   init_main
    li   0, 8          # SYS_EXIT
    li   3, 1
    sc
1:  b    1b
    .size _start, . - _start
EOF

cat >"$work/init.c" <<'EOF'
#include <astia/api/aio.h>
#include <astia/api/signal.h>

#define STDOUT_FD 1

#define AT_PHDR  3
#define AT_ENTRY 9
#define AT_NULL  0

static int streq(const char* a, const char* b) {
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }

    return *a == *b;
}

/* The initial stack is a native-word vector.  On ppc32 big-endian each slot is
 * 4 bytes: a kernel that wrote 8-byte u64 slots would put argc in the high half
 * of its slot and a native-word reader would see 0, and every pointer/auxv
 * entry would be shifted.  Assert the whole shape the ABI promises:
 *   argc, argv[0], argv NULL, envp..., envp NULL, auxv pairs..., AT_NULL.
 * Returns 0 when the layout matches, else a distinct nonzero code. */
static int initial_stack_ok(unsigned long* stack) {
    if (stack[0] != 1)
        return 1;

    if (stack[1] == 0 || !streq((const char*) stack[1], "/sbin/init"))
        return 2;

    unsigned long* cursor = stack + 2; /* argv NULL */

    if (*cursor != 0)
        return 3;

    ++cursor; /* envp entries */

    unsigned long budget = 64;

    while (*cursor != 0) {
        if (--budget == 0)
            return 4;

        ++cursor;
    }

    ++cursor; /* auxv pairs */

    int saw_phdr = 0;
    int saw_entry = 0;

    budget = 64;

    while (cursor[0] != AT_NULL) {
        if (--budget == 0)
            return 5;

        if (cursor[0] == AT_PHDR && cursor[1] != 0)
            saw_phdr = 1;

        if (cursor[0] == AT_ENTRY && cursor[1] != 0)
            saw_entry = 1;

        cursor += 2;
    }

    if (cursor[1] != 0)
        return 6;

    /* AT_PHDR may be 0 when the phdr table is not inside a PT_LOAD (this
     * fixture links with 4 KiB max-page-size), so require at least one of
     * the address auxv entries to be live. */
    if (!saw_phdr && !saw_entry)
        return 7;

    return 0;
}

static astia_sqe* claim_write(astia_rings* ring, uint64_t address, uint32_t length,
                             uint64_t tag) {
    astia_sqe* sqe = astia_sqe_slot(ring);
    if (sqe == 0)
        return 0;

    sqe->op        = OP_WRITE;
    sqe->flags     = 0;
    sqe->fd        = STDOUT_FD;
    sqe->op_flags  = 0;
    sqe->offset    = 0;
    sqe->address   = address;
    sqe->length    = length;
    sqe->aux       = 0;
    sqe->user_data = tag;

    return sqe;
}

/* Pure user-mode work, long enough (tens of millions of instructions) that
 * the decrementer tick lands here and has to preempt and resume this thread. */
static void busy_loop(void) {
    unsigned long counter = 0;

    for (unsigned long i = 0; i < 40000000ul; ++i)
        __asm__ volatile("addi %0, %0, 1" : "+r"(counter));

    __asm__ volatile("" : : "r"(counter));
}

static astia_rings* live_ring;

/* Runs in user mode when the deliberate bad access below is delivered. */
static void segv_handler(int32_t signo, astia_siginfo_t* info, void* context) {
    static const char message[] = "ppc32: SIGSEGV handler ran\n";

    (void) context;

    if (live_ring != 0 &&
        claim_write(live_ring, (uint64_t) (uintptr_t) message, sizeof message - 1,
                    0x5e6) != 0) {
        astia_sq_publish(live_ring, 1);
        (void) astia_io_submit(live_ring, 1);
    }

    /* Chosen status: only the handler can produce it, and it requires the
     * delivered siginfo to name the faulting signal and address. */
    const int correct = signo == 11 && info != 0 && info->signo == 11 &&
                        info->addr == 0xdead0000ul;

    astia_exit(correct ? 66 : 67);
}

/* Trampoline the handler returns through (never reached here: it exits). */
__attribute__((noreturn)) static void signal_restorer(void) {
    astia_raw6(SYS_SIGRETURN, 0, 0, 0, 0, 0, 0);
    for (;;)
        ;
}

/* Deliberate user-mode bad access from the ordinary stack. */
static void crash_with_bad_access(void) {
    *(volatile unsigned long*) 0xdead0000ul = 1;
}

/* Deliberate user-mode bad access with a stack pointer that has no mapping:
 * the kernel must switch to the thread's kernel stack before building its
 * frame, then take the default SIGSEGV action. */
__attribute__((noreturn)) static void crash_with_unmapped_stack(void) {
    __asm__ volatile(
        "lis 1, 0x3000\n\t" /* r1 = 0x30000000, unmapped */
        "lis 3, 0xdead\n\t"
        "lwz 3, 0(3)\n\t"   /* deliberate bad load */
        "1: b 1b\n\t"
        : : : "r3", "memory");
    __builtin_unreachable();
}

void init_main(unsigned long* initial_stack) {
    const unsigned long argc = initial_stack[0];
    static const char greeting[] = "hello from ppc32 init\n";

    /* 0x50 + code: the native-word startup vector did not match the ABI. */
    const int stack_status = initial_stack_ok(initial_stack);

    if (stack_status != 0)
        astia_exit(0x50 + stack_status);

    astia_rings* ring = 0;
    if (astia_io_setup(16, 0, &ring) < 0)
        astia_exit(1);

    if (claim_write(ring, (uint64_t) (uintptr_t) greeting, sizeof greeting - 1,
                    argc + 0x5a) == 0)
        astia_exit(2);

    astia_sq_publish(ring, 1);

    if (astia_io_submit(ring, 1) < 0)
        astia_exit(3);

    astia_cqe* cqe = 0;
    while ((cqe = astia_cq_peek(ring)) == 0)
        astia_yield();

    const int32_t result = cqe->result;

    astia_cq_consume(ring, 1);

    live_ring = ring;

    if (result < 0)
        astia_exit(4);

#if WITH_SIGNAL_HANDLER
    astia_sigaction_t action = {0};
    action.handler  = (uintptr_t) segv_handler;
    action.flags    = ASTIA_SA_SIGINFO;
    action.restorer = (uintptr_t) signal_restorer;

    if (astia_sigaction(11 /* SIGSEGV */, &action, 0) < 0)
        astia_exit(5);
#endif

    busy_loop();

#if WITH_SIGNAL_HANDLER
    crash_with_bad_access();

    /* The handler exits; reaching this means delivery failed. */
    astia_exit(6);
#else
    crash_with_unmapped_stack();
#endif
}
EOF

# The image base is the ppc32 user layout's image_base (0x20000000).  Sections
# start on their own pages: a writable range sharing a page with executable
# text would make that page W+X, which the loader rejects.
cat >"$work/init.ld" <<'EOF'
ENTRY(_start)
SECTIONS
{
    . = 0x20000000;
    .text   : { *(.text .text.*) }
    . = ALIGN(4096);
    .rodata : { *(.rodata .rodata.*) }
    . = ALIGN(4096);
    .data   : { *(.data .data.*) }
    .bss    : { *(.bss .bss.*) *(COMMON) }
}
EOF

compile=(
    --target=powerpc-unknown-eabi -m32 -mbig-endian -mno-altivec -mno-vsx
    -ffreestanding -fno-builtin -fno-pic -fno-pie -O2
    -I"${PORT_ROOT}/include" -I"${PORT_ROOT}/include/arch/ppc"
)
clang "${compile[@]}" -c "$work/init.S" -o "$work/init_start.o"

# One QEMU boot per case: the same fixture built with or without a SIGSEGV
# handler.  $3 is the termination line, $4 an optional extra line.
run_case() {
    local name="$1" handler="$2" expected="$3" extra="${4:-}"
    local case_dir="$work/case-$name"

    mkdir -p "$case_dir/root/sbin" "$case_dir/root/dev" "$case_dir/root/tmp"

    clang "${compile[@]}" -DWITH_SIGNAL_HANDLER="$handler" -c "$work/init.c" \
        -o "$case_dir/init.o"
    clang --target=powerpc-unknown-eabi -m32 -mbig-endian -fuse-ld=lld \
        -nostdlib -static -no-pie -Wl,-T,"$work/init.ld" -Wl,-z,max-page-size=4096 \
        -o "$case_dir/root/sbin/init" "$work/init_start.o" "$case_dir/init.o"

    header="$("$PORT_READELF" -h "$case_dir/root/sbin/init")"
    grep -q 'Class:.*ELF32' <<<"$header" || port_die "fixture is not ELF32"
    grep -q 'Data:.*big endian' <<<"$header" || port_die "fixture is not big-endian"
    grep -q 'Machine:.*PowerPC' <<<"$header" || port_die "fixture is not PowerPC"
    grep -q 'Type:.*EXEC' <<<"$header" || port_die "fixture is not a static executable"

    (
        cd "$case_dir/root"
        find . -print | cpio -o --format=newc --quiet >"$case_dir/initrd.cpio"
    )

    PORT_LOG="$case_dir/serial.log"
    PORT_QEMU_OUTPUT="$case_dir/qemu.log"
    PORT_QEMU_ARGS=(
        -M ppce500 -m 128M -display none -monitor none -no-reboot -nic none
        -serial "file:$case_dir/serial.log"
        -initrd "$case_dir/initrd.cpio"
    )

    port_run_qemu

    # The FDT handoff reaches boot_info and the initrd VFS mounts it.
    port_require_pattern '^initrd: base=0x[0-9a-f]+ size=0x[0-9a-f]+$'
    port_require_pattern 'fs::initrd: raw container,'
    # The kernel opened /sbin/init, accepted the ELF32 executable, built the
    # user stack and ran it in problem state: the fixture's AIO write reaches
    # the console.
    port_require_pattern 'init launched pid=1'
    port_require_pattern 'hello from ppc32 init'
    # The timer preempts the busy loop under the process PID.
    port_require_pattern 'sched: preempted user context tick=[0-9]+ pid=[1-9][0-9]*'
    port_require_pattern "$expected"

    if [[ -n "$extra" ]]; then
        port_require_pattern "$extra"
    fi

    port_reject_pattern 'fault: exception='
    port_reject_pattern 'unable to launch init'
}

# Case 1: an installed SIGSEGV handler runs in user mode, writes its own line
# through the ring and exits with a status only it can produce.
run_case handler 1 'init exited pid=1 status=16896' 'ppc32: SIGSEGV handler ran'

# Case 2: no handler, and the crash uses an unmapped stack pointer, so the
# kernel must have switched stacks before the default SIGSEGV action
# terminated the process cleanly (status 11).
run_case default 0 'init exited pid=1 status=11'

port_pass
