#!/usr/bin/env bash
# Boot the generic ppc32 kernel on QEMU ppce500 into a freestanding /sbin/init
# running in user mode, four times:
#   - with a SIGSEGV handler installed: a bad load is delivered to the handler,
#     which writes its own line and exits 66;
#   - without one: a bad load from an unmapped stack is terminated by the
#     default action (status 11), which also proves the kernel switched to its
#     own stack first;
#   - with a handler that faults again: SIGSEGV is blocked while its handler
#     runs, so the second fault must take the default action (status 11) after
#     exactly one handler entry instead of recursing;
#   - the same handler with SA_NODEFER: the signal is not blocked, so the
#     handler re-enters, but the kernel's nesting bound must stop it after a
#     fixed number of entries (status 11) instead of exhausting the stack;
#   - the same with an ordinary signal nested inside the fault handler: its
#     sigreturn must restore its own saved depth, not release the fault frame;
#   - the same with the fault marker cleared from the saved context before
#     sigreturn: the kernel-side frame record still refuses to release it;
#   - with a handler that forges its saved context (supervisor MSR, kernel
#     NIP) and calls sigreturn: each forged image must be refused with
#     -EFAULT, so the handler keeps running instead of being restored.
# In every run the init also exercises timer preemption, creates a second user
# thread (context_prepare_user_start) and forks a child process
# (context_prepare_fork): both run in problem state with the registers their
# creator passed, and the parent joins/reaps them.
# The kernel reaps pid 1 and panics with "init terminated" by design, so the
# marker assertions are the verification.
#
# QEMU's ppce500 machine publishes -initrd through /chosen/linux,initrd-start
# and linux,initrd-end, which is exactly the handoff the FDT parser consumes;
# no patched DTB or loader device is needed.  The initrd lives at 64 MiB, below
# the kernel's 96 MiB heap window.
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load ppc-e500 || {
    echo "no QEMU recipe for ppc-e500" >&2
    exit 2
}

PORT_NAME=ppc-generic
PORT_ARCH=ppc
PORT_PLATFORM=e500
PORT_BOOT=virt
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-ppc-e500.cmake"
PORT_BUILD_DIR="${ASTIA_PPC_KERNEL_BUILD:-${PORT_ROOT}/build/ppc-generic}"
PORT_TARGET=astiakrn
PORT_IMAGE="${PORT_BUILD_DIR}/src/astiakrn"
PORT_READELF="${READELF:-readelf}"
PORT_QEMU="${QEMU:-$PORT_QEMU}"
PORT_TIMEOUT="${ASTIA_PPC_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
PORT_CMAKE="${CMAKE:-cmake}"
PORT_CMAKE_GENERATOR=Ninja
# The assembly probe is compiled only for this smoke.  It lets the fixture
# prove the scheduled-thread SPRG3 nesting path without changing production
# generic-kernel behavior.
PORT_CMAKE_ARGS=(
    -DASTIA_PPC_GENERIC=ON
    -DCMAKE_ASM_FLAGS=-DASTIA_PPC_NESTED_GUARD_PROBE
)
EXTERNAL_MODULE_REPOS=()
for repo in "${PORT_ROOT}"/../astiamod-*; do
    [[ -d "$repo" ]] && EXTERNAL_MODULE_REPOS+=("$repo")
done
if [[ ${#EXTERNAL_MODULE_REPOS[@]} -gt 0 ]]; then
    _joined_repos=$(IFS=';'; echo "${EXTERNAL_MODULE_REPOS[*]}")
    PORT_CMAKE_ARGS+=("-DASTIA_EXTERNAL_MODULE_REPOS=${_joined_repos}")
fi
PORT_QEMU_ARGS=(
    $PORT_QEMU_MACHINE
    -m "$PORT_QEMU_MEMORY"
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

# The PCI case loads the RTL8139 driver as an ET_REL module; building it here
# also proves the ppc32 module toolchain (no -mgeneral-regs-only, 64-bit
# atomics lowered by the arch runtime) works for drivers, not just the image.
"${PORT_CMAKE:-cmake}" --build "$PORT_BUILD_DIR" --target rtl8139_module --parallel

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
#include <astia/api/errno.h>
#include <astia/api/signal.h>
#include <astia/api/syscalls.h>
#include <astia/api/termios.h>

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

/* One AIO write on a private ring: threads and forked children print through
 * this instead of sharing the parent's ring. */
static long say(const char* text, unsigned long length) {
    astia_rings* ring = 0;

    if (astia_io_setup(8, 0, &ring) < 0)
        return -1;

    if (claim_write(ring, (uint64_t) (uintptr_t) text, (uint32_t) length, 0x77) == 0) {
        (void) astia_io_destroy(ring);
        return -2;
    }

    astia_sq_publish(ring, 1);

    if (astia_io_submit(ring, 1) < 0) {
        (void) astia_io_destroy(ring);
        return -3;
    }

    astia_cqe* cqe = 0;
    while ((cqe = astia_cq_peek(ring)) == 0)
        astia_yield();

    const long result = cqe->result;

    astia_cq_consume(ring, 1);
    (void) astia_io_destroy(ring);
    return result;
}

/* ---- TLS ---------------------------------------------------------------
 * Settled convention (issue #544): r13 is the astia thread pointer.  The TCB
 * header sits at r13 and the PT_TLS image at r13 + tls_thread_pointer_offset()
 * (16 bytes), so the first TLS variable is TP + 16.
 *
 * Compiler @tprel sequences do not address r13: the ppc32 SysV ABI reserves
 * r2 as the thread pointer used by codegen and fixes it 0x7000 bytes past the
 * first byte of the static TLS block (glibc's TLS_TCB_OFFSET).  The kernel
 * derives r2 = r13 + 0x7000 + 16 on user entry, so ordinary __thread code
 * works while r13 still owns the astia TCB.  tls_probe is accessed both
 * through clang-generated code and explicitly through r13, and the two views
 * must name the same object. */
#define TLS_HEADER_BYTES 16
/* Keep in sync with tls_codegen_offset in kernel/src/arch/ppc/port.cpp. */
#define TLS_CODEGEN_OFFSET (0x7000 + TLS_HEADER_BYTES)

__thread volatile unsigned long tls_probe = 0xA5A5A5A5ul;

static unsigned long tls_load(unsigned int offset) {
    unsigned long value;

    __asm__ volatile("lwzx %0, 13, %1" : "=r"(value) : "r"(offset) : "memory");

    return value;
}

static void tls_store(unsigned int offset, unsigned long value) {
    __asm__ volatile("stwx %0, 13, %1" : : "r"(value), "r"(offset) : "memory");
}

static unsigned long thread_pointer(void) {
    unsigned long value;

    __asm__ volatile("mr %0, 13" : "=r"(value));

    return value;
}

/* r2, the base clang's ppc32 @tprel sequences address. */
static unsigned long compiler_thread_pointer(void) {
    unsigned long value;

    __asm__ volatile("mr %0, 2" : "=r"(value));

    return value;
}

/* The kernel writes the thread pointer as a u64 self reference at TP; ppc32
 * is big-endian, so the low word of the 32-bit pointer sits at TP + 4. */
static int tcb_self_matches(unsigned long thread_pointer_value) {
    return tls_load(0) == 0 && tls_load(4) == thread_pointer_value;
}

static volatile unsigned long tls_thread_tp;
static volatile unsigned long tls_thread_seen;
static volatile unsigned long tls_thread_readback;
static volatile unsigned long tls_thread_compiler_seen;
static volatile unsigned long tls_thread_compiler_readback;
static volatile unsigned long tls_thread_compiler_address;
static volatile int          tls_thread_ok;
static volatile int          tls_thread_compiler_ok;

static void tls_thread_main(void* argument0, void* argument1) {
    (void) argument0;
    (void) argument1;

    tls_thread_tp   = thread_pointer();
    tls_thread_seen = tls_load(TLS_HEADER_BYTES);

    /* Ordinary __thread code first: at clone time this thread's copy still
     * holds main's 0xA5A5A5A5.  The kernel-derived r2 must address this
     * thread's copy, not main's. */
    tls_thread_compiler_seen     = tls_probe;
    tls_probe                    = 0xCCCCCCCCul;
    tls_thread_compiler_readback = tls_probe;
    tls_thread_compiler_address  = (unsigned long) &tls_probe;
    tls_thread_compiler_ok =
        tls_thread_compiler_seen == 0xA5A5A5A5ul &&
        tls_thread_compiler_readback == 0xCCCCCCCCul &&
        tls_thread_compiler_address == tls_thread_tp + TLS_HEADER_BYTES &&
        compiler_thread_pointer() == tls_thread_tp + TLS_CODEGEN_OFFSET;

    tls_store(TLS_HEADER_BYTES, 0xBBBBBBBBul);
    tls_thread_readback = tls_load(TLS_HEADER_BYTES);

    tls_thread_ok = tcb_self_matches(tls_thread_tp) &&
                    tls_thread_seen == 0xA5A5A5A5ul &&
                    tls_thread_readback == 0xBBBBBBBBul;

    astia_thread_exit((void*) 0xabcUL);
}

/* Main thread: the template reaches TP + 16, a new thread gets its own copy
 * at its own TP and its writes stay private.  Returns 0 on success, or the
 * 1-based stage that failed (reported as exit status 0x60 + stage). */
static int tls_check(void) {
    static char thread_stack[8192] __attribute__((aligned(16)));

    const unsigned long tp = thread_pointer();

    if (tp == 0)
        return 1;

    if (!tcb_self_matches(tp))
        return 2;

    if (tls_load(TLS_HEADER_BYTES) != 0xA5A5A5A5ul)
        return 3;

    /* Compiler-generated local-exec accesses: r2 is the ppc32 TLS base the
     * kernel derived from r13, and tls_probe is the first byte of the image. */
    if (compiler_thread_pointer() != tp + TLS_CODEGEN_OFFSET)
        return 14;

    if (tls_probe != 0xA5A5A5A5ul)
        return 15;

    if ((unsigned long) &tls_probe != tp + TLS_HEADER_BYTES)
        return 16;

    tls_probe = 0x12345678ul;

    if (tls_load(TLS_HEADER_BYTES) != 0x12345678ul)
        return 17;

    tls_probe = 0xA5A5A5A5ul; /* the new thread clones this value */

    const long tid = astia_thread_create2(
        tls_thread_main, thread_stack + sizeof thread_stack, (void*) &tls_thread_tp,
        0, 0, 0);

    if (tid < 0) {
        if (tid == -14) /* EFAULT: entry/stack rejected */
            return 11;

        if (tid == -11) /* EAGAIN: thread or TLS clone could not be built */
            return 12;

        return 13;
    }

    void* joined = 0;

    if (astia_thread_join((uint32_t) tid, &joined) < 0)
        return 5;

    if (joined != (void*) 0xabcUL)
        return 6;

    /* The thread wrote 0xBBBBBBBB to its copy: main's copy is untouched. */
    if (tls_load(TLS_HEADER_BYTES) != 0xA5A5A5A5ul)
        return 7;

    tls_store(TLS_HEADER_BYTES, 0x11111111ul);

    if (!tls_thread_ok)
        return 8;

    if (!tls_thread_compiler_ok)
        return 18;

    if (tls_thread_tp == tp)
        return 9;

    if (tls_load(TLS_HEADER_BYTES) != 0x11111111ul)
        return 10;

    if (tls_probe != 0x11111111ul)
        return 19;

    return 0;
}

/* One synchronous AIO write: submit on the ring and wait for its CQE. */
static int emit(astia_rings* ring, const void* data, unsigned long length,
                uint64_t tag) {
    if (claim_write(ring, (uint64_t) (uintptr_t) data, (uint32_t) length, tag) == 0)
        return -1;

    astia_sq_publish(ring, 1);

    if (astia_io_submit(ring, 1) < 0)
        return -1;

    astia_cqe* cqe = 0;

    while ((cqe = astia_cq_peek(ring)) == 0)
        astia_yield();

    const int32_t result = cqe->result;

    astia_cq_consume(ring, 1);

    return result;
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

/* Top of the stack the kernel handed this process (the startup vector).  The
 * signal frame is built below it, so a handler's stack must be inside. */
static unsigned long stack_top;

/* The ppc32 ABI enters a function with a 16-byte aligned SP and a valid
 * 8-byte linkage area above it.  Returns 0 when the entered handler obeys
 * that, else a distinct nonzero code.  Always inlined so the r1 it reads is
 * the handler's own frame: its back chain is then the entry SP. */
static inline __attribute__((always_inline)) int handler_stack_ok(void) {
    unsigned long sp;
    __asm__ volatile("mr %0, 1" : "=r"(sp));

    const unsigned long chain = ((volatile unsigned long*) sp)[0];
    const unsigned long entry = chain > sp ? chain : sp;

    if ((entry & 15ul) != 0)
        return 1;

    /* The stack grows down from stack_top; the signal frame plus this call
     * depth is far below 64 KiB, so a larger gap means SP is not the stack
     * the process was given. */
    if (entry + 8 > stack_top || sp + 8 > stack_top || stack_top - entry > 0x10000ul)
        return 2;

    /* The linkage area belongs to the caller (the kernel): its back chain is
     * terminated.  The LR save word above it is the handler's own return
     * address, written by its prologue. */
    if (((volatile unsigned long*) entry)[0] != 0)
        return 3;

    return 0;
}

/* Runs in user mode when the deliberate bad access below is delivered. */
static void segv_handler(int32_t signo, astia_siginfo_t* info, void* context) {
    static const char message[] = "ppc32: SIGSEGV handler ran\n";

    (void) context;

    const int stack_status = handler_stack_ok();

    if (stack_status != 0)
        astia_exit(0x68 + stack_status);

    if (live_ring != 0 &&
        claim_write(live_ring, (uint64_t) (uintptr_t) message, sizeof message - 1,
                    0x5e6) != 0) {
        astia_sq_publish(live_ring, 1);
        (void) astia_io_submit(live_ring, 1);
    }

    /* The saved signal context carries the interrupted thread pointer in its
     * r13 word (word 30 of the image; the C context mirrors the kernel's
     * 39-word layout) and the compiler TLS base in its r2 word (word 32,
     * after r0).  Both must equal the live registers, not the blocked mask
     * that follows the image. */
    unsigned long live_tp;
    __asm__ volatile("mr %0, 13" : "=r"(live_tp));
    const unsigned long live_r2 = compiler_thread_pointer();
    const unsigned long saved_tp = ((const unsigned long*) context)[30];
    const unsigned long saved_r2 = ((const unsigned long*) context)[32];

    /* Chosen status: only the handler can produce it, and it requires the
     * delivered siginfo to name the faulting signal and address and the
     * context to carry the live thread pointer and TLS base. */
    const int correct = signo == 11 && info != 0 && info->signo == 11 &&
                        info->addr == 0xdead0000ul && context != 0 &&
                        saved_tp == live_tp && saved_r2 == live_r2;

    astia_exit(correct ? 66 : 67);
}

/* Trampoline the handler returns through (never reached here: it exits). */
__attribute__((noreturn)) static void signal_restorer(void) {
    astia_raw6(SYS_SIGRETURN, 0, 0, 0, 0, 0, 0);
    for (;;)
        ;
}

#if WITH_NESTED_SIGNAL
/* An ordinary signal delivered while the fault handler runs.  Its handler
 * returns through sigreturn, which must restore the depth recorded at its own
 * delivery instead of releasing the fault frame below it. */
static volatile unsigned long nested_usr1_context;
static volatile unsigned long nested_usr1_entries;

static void nested_usr1_handler(int32_t signo, astia_siginfo_t* info, void* context) {
    (void) info;

    if (signo != 10 || context == 0)
        astia_exit(0xb0);

    nested_usr1_context = (unsigned long) context;
    ++nested_usr1_entries;
}

__attribute__((noreturn)) static void nested_usr1_restorer(void) {
    __asm__ volatile(
        "mr 3, %[context]\n\t"
        "li 0, %c[nr]\n\t"
        "sc\n\t"
        :
        : [context] "r"(nested_usr1_context), [nr] "i"(SYS_SIGRETURN)
        : "r0", "r3", "memory");

    for (;;)
        ;
}
#endif

/* The handler faults again while SIGSEGV is blocked by the automatic mask.
 * POSIX takes the default action on that second fault, so this handler runs
 * exactly once and the process dies with status 11 instead of recursing until
 * the user stack runs out.  With SA_NODEFER the signal is not blocked and the
 * handler re-enters itself, but the kernel's fault-nesting bound terminates
 * the process after ASTIA_MAX_NESTED_FAULTS entries.  Reaching the exit after
 * the fault would mean the second fault was swallowed. */
static void recursive_segv_handler(int32_t signo, astia_siginfo_t* info,
                                   void* context) {
    static const char message[] = "ppc32: recursive SIGSEGV handler ran\n";

    (void) signo;
    (void) info;

    if (live_ring != 0 &&
        claim_write(live_ring, (uint64_t) (uintptr_t) message, sizeof message - 1,
                    0x5e8) != 0) {
        astia_sq_publish(live_ring, 1);
        (void) astia_io_submit(live_ring, 1);
    }

#if WITH_NESTED_SIGNAL
    astia_sigaction_t nested = {0};
    nested.handler           = (uintptr_t) nested_usr1_handler;
    nested.flags             = ASTIA_SA_SIGINFO;
    nested.restorer          = (uintptr_t) nested_usr1_restorer;

    if (astia_sigaction(10 /* SIGUSR1 */, &nested, 0) < 0)
        astia_exit(0xb1);

    if (astia_kill(astia_getpid(), 10) < 0)
        astia_exit(0xb2);

    /* The nested handler ran and returned through sigreturn. */
    if (nested_usr1_entries == 0)
        astia_exit(0xb4);
#else
    (void) context;
#endif

#if WITH_FORGED_SIGRETURN
    if (context != 0) {
        astia_ppc_signal_context_t* saved = (astia_ppc_signal_context_t*) context;

        /* Clear the port's fault marker in the user-writable saved context:
         * the kernel-side frame record, not this word, decides the depth. */
        saved->flags &= ~2u;
        (void) astia_raw6(SYS_SIGRETURN, (long) context, 0, 0, 0, 0, 0);
    }

    astia_exit(0xb3);
#endif

    *(volatile unsigned long*) 0xdead1000ul = 1;

    astia_exit(0x51);
}

/* Deliberate user-mode bad access from the ordinary stack. */
static void crash_with_bad_access(void) {
    *(volatile unsigned long*) 0xdead0000ul = 1;
}

/* The vector-side probe turns this user fault into a second trap while the
 * first exception is still in flight.  Leave r1 unmapped so a nested path
 * that incorrectly falls back to SPRG1 cannot push its diagnostic frame. */
__attribute__((noreturn)) static void crash_with_nested_guard_probe(void) {
    __asm__ volatile(
        "lis 1, 0x3000\n\t"
        "lis 3, 0xdead\n\t"
        "ori 3, 3, 0xbeef\n\t"
        "li 4, 1\n\t"
        "stw 4, 0(3)\n\t"
        "1: b 1b\n\t"
        : : : "r3", "r4", "memory");
    __builtin_unreachable();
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

/* A second user thread in the same address space: context_prepare_user_start
 * builds its first ring-3 entry, the argument is the ABI's first register and
 * the thread must run on the stack the creator supplied. */
static volatile long init_pid;
static char          thread_stack[8192] __attribute__((aligned(16)));

static void thread_main(void* argument) {
    if ((unsigned long) argument != 0x5eedUL)
        astia_exit(0x71);

    if (astia_getpid() != init_pid)
        astia_exit(0x72);

    unsigned long sp;
    __asm__ volatile("mr %0, 1" : "=r"(sp));

    if (sp < (unsigned long) thread_stack ||
        sp >= (unsigned long) (thread_stack + sizeof thread_stack))
        astia_exit(0x74);

    /* The entry linkage word (top-16) was pre-filled by the creator; the
     * kernel must have terminated it (back chain 0) before entering here. */
    if (((volatile unsigned long*) (thread_stack + sizeof thread_stack))[-4] != 0)
        astia_exit(0x75);

    static const char line[] = "thread: ppc32 user thread running\n";

    if (say(line, sizeof line - 1) < 0)
        astia_exit(0x73);

#if WITH_NESTED_GUARD_PROBE
    crash_with_nested_guard_probe();
#endif

    astia_thread_exit((void*) 0xabcUL);
}

static void thread_check(void) {
    init_pid = astia_getpid();

    /* Garbage in the linkage area: only the entry path can clear it. */
    ((volatile unsigned long*) (thread_stack + sizeof thread_stack))[-4] = 0xaaaaaaaaUL;

    const long tid = astia_thread_create(
        thread_main, thread_stack + sizeof thread_stack, (void*) 0x5eedUL);
    if (tid <= 0)
        astia_exit(0x10);

    void* joined = 0;
    if (astia_thread_join((uint32_t) tid, &joined) < 0)
        astia_exit(0x11);

    if ((unsigned long) joined != 0xabcUL)
        astia_exit(0x12);
}

/* A second thread with an ordinary C entry: the compiler emits a real
 * prologue that stores to the stack before the first call, and the frame is
 * larger than a page so the prologue reaches a stack page the entry linkage
 * stores did not warm.  The body runs long enough to be timer-preempted and
 * writes a global, so a lost or foreign context shows up in the joined
 * result.  This is the #584 shape: a C entry, unlike the naked thread below,
 * uses its user stack before its first syscall. */
static volatile unsigned long cprologue_marker;
static char cprologue_stack[8192] __attribute__((aligned(16)));

__attribute__((noinline)) static unsigned long cprologue_sum(unsigned long base,
                                                            unsigned long count) {
    unsigned long slots[24];

    for (unsigned long i = 0; i < 24; ++i)
        slots[i] = base + i * count;

    unsigned long sum = 0;

    for (unsigned long i = 0; i < 24; ++i)
        sum += slots[i];

    return sum;
}

static void cprologue_thread_main(void* argument) {
    /* Reach past the page the entry linkage stores warmed: the second stack
     * page is mapped in the page table but absent from the software TLB. */
    volatile unsigned long big[1200];

    for (unsigned long i = 0; i < 1200; ++i)
        big[i] = i;

    if (big[1199] != 1199)
        astia_thread_exit((void*) 0x1fd);

    unsigned long frame[32];

    for (unsigned long i = 0; i < 32; ++i)
        frame[i] = (unsigned long) argument + i;

    cprologue_marker = frame[7];

    unsigned long sum = 0;

    for (unsigned long round = 0; round < 200000; ++round)
        sum += cprologue_sum(round, 3);

    if (sum == 0 || cprologue_marker != (unsigned long) argument + 7)
        astia_thread_exit((void*) 0x1ff);

    astia_thread_exit((void*) 0xabe);
}

static void thread_cprologue_check(void) {
    const long tid = astia_thread_create(
        cprologue_thread_main, cprologue_stack + sizeof cprologue_stack,
        (void*) 0x1234UL);
    if (tid <= 0)
        astia_exit(0x1c);

    void* joined = 0;
    if (astia_thread_join((uint32_t) tid, &joined) < 0)
        astia_exit(0x1d);

    if ((unsigned long) joined != 0xabeUL)
        astia_exit(0x1e);
}

/* The same C-prologue shape on a lazy MAP_STACK mapping: only the top page
 * is resident at entry, so the prologue's >4 KiB frame faults the second page
 * in on demand - in user mode, with SPRG3 as the entry stack. */
static volatile unsigned long mmap_cprologue_marker;

static void mmap_cprologue_thread_main(void* argument) {
    unsigned long frame[1200];

    for (unsigned long i = 0; i < 1200; ++i)
        frame[i] = (unsigned long) argument * 3 + i;

    if (frame[1199] != (unsigned long) argument * 3 + 1199)
        astia_thread_exit((void*) 0x1fc);

    mmap_cprologue_marker = frame[1199];

    astia_thread_exit((void*) 0xac0UL);
}

static void thread_mmap_cprologue_check(void) {
    const long stack = astia_mmap(0, 16384, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (stack <= 0)
        astia_exit(0x47);

    const long tid = astia_thread_create(mmap_cprologue_thread_main,
                                         (char*) stack + 16384, (void*) 0x77UL);
    if (tid <= 0)
        astia_exit(0x48);

    void* joined = 0;
    if (astia_thread_join((uint32_t) tid, &joined) < 0)
        astia_exit(0x49);

    if ((unsigned long) joined != 0xac0UL)
        astia_exit(0x4a);

    if (mmap_cprologue_marker == 0)
        astia_exit(0x4b);

    if (astia_munmap((char*) stack, 16384) < 0)
        astia_exit(0x4c);
}

/* The #584 shape, pushed: two C-prologue threads share one lazy MAP_STACK
 * mapping and each first-touches its pages through a deep recursive chain.
 * Every level's frame is over a page, so a chain crosses a dozen pages, each
 * one a Data TLB fault handled on the thread's kernel stack; the spin loops
 * between chains keep the decrementer preempting the threads while those
 * faults are in flight, so the entry path is exercised with the timer
 * pending and with a switch possible inside a fault.  A wrong result means
 * a lost or foreign context, a hang means the entry re-entered on an invalid
 * stack (bounded by the QEMU timeout), and a panic names the fault. */
static volatile unsigned long stress_burn;

__attribute__((noinline)) static unsigned long stress_deep(unsigned long depth,
                                                          unsigned long seed) {
    volatile unsigned long frame[640]; /* 2560 bytes: a page and a half */

    for (unsigned long i = 0; i < 640; ++i)
        frame[i] = seed + depth * 7 + i;

    unsigned long sum = 0;

    for (unsigned long i = 0; i < 640; ++i)
        sum += frame[i];

    if (depth != 0)
        sum += stress_deep(depth - 1, seed ^ (depth << 4));

    return sum;
}

static void stress_spin(unsigned long rounds) {
    for (unsigned long i = 0; i < rounds; ++i)
        stress_burn += i;
}

static void stress_thread_main(void* argument) {
    /* The prologue's own frame is bigger than a page too, so the first
     * touch of this stack after entry is already two pages down. */
    volatile unsigned long entry_frame[1200];

    entry_frame[0]    = 1;
    entry_frame[1199] = 2;

    const unsigned long base = (unsigned long) argument;

    for (unsigned long round = 0; round < 32; ++round) {
        stress_spin(200000);

        const unsigned long value = stress_deep(12, base + round);

        if (value != stress_deep(12, base + round))
            astia_thread_exit((void*) 0xdead0001UL);

        stress_spin(200000);
    }

    astia_thread_exit((void*) 0x584UL);
}

/* One pair of stress threads on [base, base + bytes): the upper half for the
 * second thread, the lower half for the first.  Returns 0 on success or the
 * fixture status to exit with. */
static int stress_pair(char* base, unsigned long bytes) {
    const long first = astia_thread_create(stress_thread_main, base + bytes / 2,
                                           (void*) 0x5a5aUL);
    if (first <= 0)
        return 0x56;

    const long second = astia_thread_create(stress_thread_main, base + bytes,
                                            (void*) 0xa5a5UL);
    if (second <= 0)
        return 0x57;

    void* joined = 0;
    if (astia_thread_join((uint32_t) first, &joined) < 0)
        return 0x5d;

    if ((unsigned long) joined != 0x584UL)
        return 0x5e;

    joined = 0;
    if (astia_thread_join((uint32_t) second, &joined) < 0)
        return 0x5f;

    if ((unsigned long) joined != 0x584UL)
        return 0x59;

    return 0;
}

static void thread_stress_check(void) {
    /* The .bss stack is the shape the issue reported as reproducible too:
     * image-backed pages, materialised on first touch instead of grown. */
    static char bss_stack[131072] __attribute__((aligned(16)));

    int status = stress_pair(bss_stack, sizeof bss_stack);

    if (status != 0)
        astia_exit((unsigned long) status);

    const unsigned long bytes = 131072;

    const long stack = astia_mmap(0, bytes, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (stack <= 0)
        astia_exit(0x55);

    status = stress_pair((char*) stack, bytes);

    if (status != 0)
        astia_exit((unsigned long) status);

    if (astia_munmap((char*) stack, bytes) < 0)
        astia_exit(0x5b);
}

/* A second thread whose stack is an mmap'd page range instead of .bss: the
 * libc pthreads shape, and the mapping must be a VMA the thread can use.
 * The entry is naked: a C prologue would itself use the fresh stack, muddying
 * whether the stack mapping or the bootstrap is at fault.  Exit with a known
 * result through the raw trap instead. */
__attribute__((naked, noreturn)) static void mmap_thread_main(void*) {
    __asm__ volatile(
        "li 0, 17\n\t"  /* SYS_THREAD_EXIT */
        "li 3, 0xabd\n\t"
        "sc\n\t"
        "1: b 1b\n\t");
}

static void thread_mmap_stack_check(void) {
    const long stack = astia_mmap(0, 16384, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack <= 0)
        astia_exit(0x17);

    char* const stack_base = (char*) stack;

    /* Touch every page from the init thread: anonymous mappings are eager,
     * so a fault here would mean the mmap itself is wrong. */
    for (unsigned long offset = 0; offset < 16384; offset += 4096)
        stack_base[offset] = 0x33;

    const long tid = astia_thread_create(mmap_thread_main, stack_base + 16384, (void*) 0);
    if (tid <= 0)
        astia_exit(0x18);

    void* joined = 0;
    if (astia_thread_join((uint32_t) tid, &joined) < 0)
        astia_exit(0x19);

    if ((unsigned long) joined != 0xabdUL)
        astia_exit(0x1a);

    if (astia_munmap(stack_base, 16384) < 0)
        astia_exit(0x1b);
}

/* mmap on a unified-address-space port: the hint check must accept the user
 * window even though kernel_base is 0, while non-user and overflowing ranges
 * stay rejected.  Anonymous private memory is the normal libc request. */
static void mmap_check(void) {
    const unsigned long page = 4096;

    /* No hint: the placer chooses an address in the user arena. */
    long mapped = astia_mmap(0, page, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapped <= 0)
        astia_exit(0x30);

    volatile unsigned char* data = (volatile unsigned char*) mapped;

    data[0]        = 0x5a;
    data[page - 1] = 0xa5;

    if (data[0] != 0x5a || data[page - 1] != 0xa5)
        astia_exit(0x31);

    /* mprotect: drop write, read back, restore write. */
    if (astia_mprotect((void*) data, page, PROT_READ) < 0)
        astia_exit(0x32);

    if (data[0] != 0x5a)
        astia_exit(0x33);

    if (astia_mprotect((void*) data, page, PROT_READ | PROT_WRITE) < 0)
        astia_exit(0x34);

    /* msync on a real (private anonymous) mapping: nothing to write back. */
    if (astia_msync((void*) data, page, MS_SYNC) < 0)
        astia_exit(0x35);

    /* MAP_FIXED inside the user window lands exactly where asked. */
    mapped = astia_mmap((void*) 0x50000000ul, page, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (mapped != 0x50000000l)
        astia_exit(0x36);

    volatile unsigned char* fixed = (volatile unsigned char*) mapped;

    fixed[0] = 0x11;
    if (fixed[0] != 0x11)
        astia_exit(0x37);

    /* Non-user and limit-crossing hints stay rejected. */
    if (astia_mmap((void*) 0x80000000ul, page, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) >= 0)
        astia_exit(0x38);

    if (astia_mmap((void*) 0x7ffff000ul, 2 * page, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) >= 0)
        astia_exit(0x39);

    if (astia_munmap(0, page) >= 0)
        astia_exit(0x3a);

    /* Below the user window: ppc32's user arena starts at image_base
     * (0x20000000) while the kernel identity window lives below it.  A free
     * address there is not a userspace address, so every range-taking
     * memory syscall must refuse it - never map it and then refuse to
     * munmap it. */
    if (astia_mmap((void*) 0x10000000ul, page, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) >= 0)
        astia_exit(0x3d);

    if (astia_mprotect((void*) 0x10000000ul, page, PROT_READ) >= 0)
        astia_exit(0x3e);

    if (astia_msync((void*) 0x10000000ul, page, MS_SYNC) >= 0)
        astia_exit(0x3f);

    if (astia_munmap((void*) 0x10000000ul, page) >= 0)
        astia_exit(0x40);

    /* The limit/wrap validation guards the other three calls too, not just
     * mmap's hint: a range running past address_limit is refused even when
     * its first page is mapped. */
    mapped = astia_mmap((void*) 0x7ffff000ul, page, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (mapped != 0x7ffff000l)
        astia_exit(0x41);

    if (astia_mprotect((void*) 0x7ffff000ul, 2 * page, PROT_READ) >= 0)
        astia_exit(0x43);

    if (astia_msync((void*) 0x7ffff000ul, 2 * page, MS_SYNC) >= 0)
        astia_exit(0x44);

    if (astia_munmap((void*) 0x7ffff000ul, 2 * page) >= 0)
        astia_exit(0x45);

    if (astia_munmap((void*) 0x7ffff000ul, page) < 0)
        astia_exit(0x46);

    /* A negative length sign-extends into the 64-bit handler parameter and
     * hits the same len check as mmap's. */
    if (astia_mprotect((void*) data, (uint64_t) -4096, PROT_READ) >= 0)
        astia_exit(0x50);

    if (astia_munmap((void*) fixed, page) < 0)
        astia_exit(0x3b);

    if (astia_munmap((void*) data, page) < 0)
        astia_exit(0x3c);
}

/* CR across a guarded TLB refill.  A first-touch load on a fresh page takes
 * the data TLB exception (IVOR13); its vector runs a compare in the nesting
 * guard before it saves CR.  A prologue that clobbers CR0 mispredicts the
 * branch after the load even though the load itself is correct - the ppc32
 * init failure where a zero f->kind read as AF_MEM.  Set CR0=GT, fault on the
 * page, then require GT after the refill. */
static void cr_refill_check(astia_rings* ring) {
    static const char line[] = "ppc32: CR preserved across TLB refill\n";

    const unsigned long page = 4096;
    const long mapped = astia_mmap(0, page, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapped <= 0)
        astia_exit(0xc0);

    volatile unsigned* probe = (volatile unsigned*) mapped;
    int preserved = 0;

    __asm__ volatile(
        "li    9, 1\n\t"      /* CR0 = GT, distinct from the guard's EQ */
        "cmpwi 9, 0\n\t"
        "lwz   10, 0(%1)\n\t" /* first touch: guarded DTLB miss */
        "li    %0, 0\n\t"
        "bgt   1f\n\t"
        "b     2f\n\t"
        "1: li %0, 1\n\t"
        "2:\n\t"
        : "=r"(preserved)
        : "r"(probe)
        : "9", "10", "cr0", "memory");

    if (!preserved)
        astia_exit(0xc1);

    if (emit(ring, line, sizeof line - 1, 0x1b1) < 0)
        astia_exit(0xc2);

    if (astia_munmap((void*) mapped, page) < 0)
        astia_exit(0xc3);
}

/* The ppc32 ABI passes one 32-bit register per kernel long, and the kernel
 * must sign-extend it into the 64-bit dispatch: mmap's length is i64, so
 * -4096 has to be rejected by the len <= 0 check as EINVAL.  A zero-extended
 * register means 0xFFFFF000, exactly the largest length the 32-bit overflow
 * check admits, so it slips through and only fails later with ENOMEM - a
 * wrong but easy-to-miss result.  (mmap's page-rounding path is what makes
 * this length, and not 0xFFFFFFFF, reach the handler's own checks.) */
static void sign_extension_check(astia_rings* ring) {
    static const char line[] = "ppc32: negative syscall argument sign-extended\n";

    const long result = astia_mmap(0, (uint64_t) -4096, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (result != -EINVAL)
        astia_exit(0x90);

    if (emit(ring, line, sizeof line - 1, 0x5e7) < 0)
        astia_exit(0x91);
}

/* getrandom: the ppc32 kernel must seed its CSPRNG from the loader seed QEMU
 * injects through /chosen/rng-seed.  libc's arc4random aborts when getrandom
 * fails, which is exactly what sshd/login would hit, so a full-length,
 * nonzero result is the SSH-MVP contract; two consecutive draws must also
 * differ, or the buffer is not coming from a running generator.  Returns 0 on
 * success, else the fixture status to exit with. */
static int random_check(astia_rings* ring) {
    unsigned char first[32];
    unsigned char second[32];

    for (unsigned long i = 0; i < sizeof first; ++i) {
        first[i]  = 0;
        second[i] = 0;
    }

    if (astia_getrandom(first, sizeof first, 0) != (long) sizeof first)
        return 0x20;

    unsigned long seen = 0;

    for (unsigned long i = 0; i < sizeof first; ++i)
        seen |= first[i];

    if (seen == 0)
        return 0x27;

    if (astia_getrandom(second, sizeof second, 0) != (long) sizeof second)
        return 0x29;

    unsigned long different = 0;

    for (unsigned long i = 0; i < sizeof first; ++i)
        different |= (unsigned long) (first[i] ^ second[i]);

    if (different == 0)
        return 0x2a;

    static const char line[] = "ppc32: getrandom ok\n";

    if (emit(ring, line, sizeof line - 1, 0x5eb) < 0)
        return 0x28;

    return 0;
}

/* Fork: the child must resume inside the syscall with its own pid, the
 * parent's callee-saved register image and a private address space.  The
 * probe drives the trap from inline asm so r20/r30 are provably live across
 * it (a register variable would only promise the register at asm operands). */
static volatile unsigned long shared_marker;

static long fork_child(void) {
    shared_marker = 0x1111UL;

    unsigned long observed20 = 0;
    unsigned long observed30 = 0;

    register long r0 __asm__("r0") = SYS_FORK;
    register long r3 __asm__("r3") = 0;

    /* r13 is the thread pointer: plant a value the child must inherit.
     * r13 is reserved for it, so the compiler never allocates it and no
     * clobber is needed (declaring one would itself be undefined). */
    __asm__ volatile("mr 13, %0" : : "r"(0x1313UL));

    __asm__ volatile(
        "mr 20, %[magic]\n\t"
        "mr 30, %[magic]\n\t"
        "sc\n\t"
        "mr %[o20], 20\n\t"
        "mr %[o30], 30\n\t"
        : [o20] "=r"(observed20), [o30] "=r"(observed30), "+r"(r3)
        : [magic] "r"(0x1111UL), "r"(r0)
        : "r9", "r10", "r11", "r12", "r20", "r30", "xer", "ctr", "memory", "cr0");

    const long child = r3;

    if (child == 0) {
        if (observed20 != 0x1111UL || observed30 != 0x1111UL)
            astia_exit(0x21);

        unsigned long observed13;
        __asm__ volatile("mr %0, 13" : "=r"(observed13));

        if (observed13 != 0x1313UL)
            astia_exit(0x25);

        /* The fork bootstrap derives the compiler TLS base from the thread
         * pointer it inherited, even though this probe made r13 deliberately
         * non-canonical. */
        unsigned long observed2;
        __asm__ volatile("mr %0, 2" : "=r"(observed2));

        if (observed2 != 0x1313UL + TLS_CODEGEN_OFFSET)
            astia_exit(0x26);

        if (astia_getpid() == init_pid || astia_getppid() != init_pid)
            astia_exit(0x22);

        shared_marker = 0x2222UL;

        if (shared_marker != 0x2222UL)
            astia_exit(0x23);

        static const char line[] = "fork: ppc32 child running\n";

        if (say(line, sizeof line - 1) < 0)
            astia_exit(0x24);

        astia_exit(0x42);
    }

    return child;
}

static void fork_check(void) {
    const long child = fork_child();

    if (child <= 0)
        astia_exit(0x13);

    int status = 0;

    const long reaped = astia_waitpid((int32_t) child, &status);

    if (reaped != child || (status & 0x7f) != 0 || ((status >> 8) & 0xff) != 0x42)
        astia_exit(0x14);

    /* The child wrote the same virtual address; the parent still reads its
     * own value, so the two address spaces are isolated. */
    if (shared_marker != 0x1111UL)
        astia_exit(0x15);

    static const char line[] = "init: ppc32 fork child and thread ok\n";

    if (say(line, sizeof line - 1) < 0)
        astia_exit(0x16);
}

/* Non-fault signal delivery: this handler is entered from the syscall exit
 * path (the kill below), not from a fault vector.  The return image must put
 * the handler in problem state with interrupts open, so a syscall from
 * inside the handler has to work, and the handler returning through the
 * restorer (sigreturn) has to resume the interrupted kill().  The restorer
 * needs the context pointer the kernel passed to the handler; with
 * ASTIA_SA_SIGINFO it arrives as the third argument. */
static volatile int          usr1_delivered;
static volatile unsigned long usr1_context;

/* Snapshot taken the moment the interrupted kill() resumes after sigreturn:
 * r0, r2, r9, r10, r11, r12, CTR, XER. */
static volatile unsigned long resumed[8];

static void usr1_handler(int32_t signo, astia_siginfo_t* info, void* context) {
    if (signo != 10 || info == 0 || context == 0)
        astia_exit(0x80);

    const int stack_status = handler_stack_ok();

    if (stack_status != 0)
        astia_exit(0x88 + stack_status);

    usr1_context = (unsigned long) context;

    if (astia_getpid() != init_pid)
        astia_exit(0x81);

    static const char line[] = "ppc32: syscall-exit signal handler syscall ok\n";

    if (say(line, sizeof line - 1) < 0)
        astia_exit(0x82);

    usr1_delivered = 1;
}

/* Overwrite the caller-saved registers the kernel saved at the kill trap and
 * then sigreturn.  A kernel that restores its full image puts the interrupted
 * values back; one that only restores the old subset leaves these sentinels
 * (or whatever the sigreturn path clobbered) visible after resume. */
__attribute__((noreturn)) static void usr1_restorer(void) {
    __asm__ volatile(
        "mr 3, %[context]\n\t"
        "lis 10, 0xd7d7\n\t"
        "ori 10, 10, 0xd7d7\n\t"
        "mtctr 10\n\t"
        "lis 10, 0x6000\n\t"
        "mtxer 10\n\t"
        "lis 2, 0xdead\n\t"
        "ori 2, 2, 0x2222\n\t"
        "lis 9, 0xdead\n\t"
        "ori 9, 9, 0x9999\n\t"
        "lis 10, 0xdead\n\t"
        "ori 10, 10, 0xaaaa\n\t"
        "lis 11, 0xdead\n\t"
        "ori 11, 11, 0xbbbb\n\t"
        "lis 12, 0xdead\n\t"
        "ori 12, 12, 0xcccc\n\t"
        "li 0, %c[nr]\n\t"
        "sc\n\t"
        :
        : [context] "r"(usr1_context), [nr] "i"(SYS_SIGRETURN)
        : "r0", "r2", "r3", "r9", "r10", "r11", "r12", "ctr", "xer", "memory");

    for (;;)
        ;
}

/* Expected r2 (the compiler TLS base) at the trap: captured before the sc,
 * because after a failed restore the live r2 is the wrong value itself. */
static volatile unsigned long expected_r2;

/* Issue kill() from inline asm with known values live in the registers the
 * syscall image must carry, and snapshot them as soon as sigreturn resumes
 * the syscall.  r3/r4 are set here, so they are declared clobbered. */
static void kill_with_live_registers(int32_t pid, int32_t sig) {
    unsigned long r2_at_entry;

    __asm__ volatile("mr %0, 2" : "=r"(r2_at_entry));
    expected_r2 = r2_at_entry;

    __asm__ volatile(
        "lis 10, 0xc7c7\n\t"
        "ori 10, 10, 0xc7c7\n\t"
        "mtctr 10\n\t"
        "lis 10, 0xe000\n\t"
        "mtxer 10\n\t"
        "lis 9, 0x1919\n\t"
        "ori 9, 9, 0x1919\n\t"
        "lis 10, 0x1a1a\n\t"
        "ori 10, 10, 0x1a1a\n\t"
        "lis 11, 0x1b1b\n\t"
        "ori 11, 11, 0x1b1b\n\t"
        "lis 12, 0x1c1c\n\t"
        "ori 12, 12, 0x1c1c\n\t"
        "li 0, %c[kill_nr]\n\t"
        "mr 3, %[pid]\n\t"
        "mr 4, %[sig]\n\t"
        "sc\n\t"
        "stw 0, 0(%[base])\n\t"
        "stw 2, 4(%[base])\n\t"
        "stw 9, 8(%[base])\n\t"
        "stw 10, 12(%[base])\n\t"
        "stw 11, 16(%[base])\n\t"
        "stw 12, 20(%[base])\n\t"
        "mfctr 9\n\t"
        "stw 9, 24(%[base])\n\t"
        "mfxer 9\n\t"
        "stw 9, 28(%[base])\n\t"
        :
        : [base] "r"(resumed), [pid] "r"((unsigned long) pid),
          [sig] "r"((unsigned long) sig), [kill_nr] "i"(SYS_KILL)
        : "r0", "r3", "r4", "r9", "r10", "r11", "r12", "ctr", "xer", "memory",
          "cr0");
}

static void syscall_signal_check(void) {
    astia_sigaction_t action = {0};
    action.handler  = (uintptr_t) usr1_handler;
    action.flags    = ASTIA_SA_SIGINFO;
    action.restorer = (uintptr_t) usr1_restorer;

    if (astia_sigaction(10 /* SIGUSR1 */, &action, 0) < 0)
        astia_exit(0x83);

    kill_with_live_registers((int32_t) init_pid, 10);

    if (!usr1_delivered)
        astia_exit(0x85);

    /* The image is the interrupted context, so sigreturn must put back every
     * register the handler overwrote.  r2 is the TLS base and is asserted
     * against the value captured before the trap; r0 is the syscall number at
     * the sc (ABI-volatile, but part of this kernel's documented full image);
     * r9-r12, CTR and XER are the sentinels set before the sc. */
    if (resumed[0] != SYS_KILL)
        astia_exit(0xa0);

    if (resumed[1] != expected_r2)
        astia_exit(0xa1);

    if (resumed[2] != 0x19191919ul)
        astia_exit(0xa2);

    if (resumed[3] != 0x1a1a1a1aul)
        astia_exit(0xa3);

    if (resumed[4] != 0x1b1b1b1bul)
        astia_exit(0xa4);

    if (resumed[5] != 0x1c1c1c1cul)
        astia_exit(0xa5);

    if (resumed[6] != 0xc7c7c7c7ul)
        astia_exit(0xa6);

    if (resumed[7] != 0xe0000000ul)
        astia_exit(0xa7);

    static const char line[] = "ppc32: syscall-exit signal returned\n";

    if (say(line, sizeof line - 1) < 0)
        astia_exit(0x86);
}

#if WITH_SIGRETURN_ATTACK
/* Forged signal-context cases: the handler owns the context image on its own
 * stack, so it can rewrite the words sigreturn copies back into the rfi
 * state.  Both images must be refused with -EFAULT, leaving this handler
 * running:
 *   - srr1 = 0: MSR[PR]=0 with the MMU off, a resume in supervisor mode;
 *   - srr0 = 0x01000000: kernel text on this unified-address-space port.
 * Accepting either would rfi into a kernel-controlled execution environment,
 * so the only safe observable is the error return; the success path exits
 * with a status only this handler can produce. */
static void attack_handler(int32_t signo, astia_siginfo_t* info, void* context) {
    (void) info;

    if (signo != 10 || context == 0)
        astia_exit(0xa0);

    unsigned long* image = (unsigned long*) context;

    /* layout: mode, r3..r8, srr0, srr1, sp, ... */
    enum { IMAGE_SRR0 = 7, IMAGE_SRR1 = 8 };

    const unsigned long saved_srr0 = image[IMAGE_SRR0];
    const unsigned long saved_srr1 = image[IMAGE_SRR1];

    image[IMAGE_SRR1] = 0;
    if (astia_raw6(SYS_SIGRETURN, (long) context, 0, 0, 0, 0, 0) != -EFAULT)
        astia_exit(0xa1);

    image[IMAGE_SRR1] = saved_srr1;
    image[IMAGE_SRR0] = 0x01000000ul;
    if (astia_raw6(SYS_SIGRETURN, (long) context, 0, 0, 0, 0, 0) != -EFAULT)
        astia_exit(0xa2);

    image[IMAGE_SRR0] = saved_srr0;

    static const char line[] = "ppc32: forged sigreturn refused\n";

    if (say(line, sizeof line - 1) < 0)
        astia_exit(0xa3);

    astia_exit(0xa4);
}

static void sigreturn_attack_check(void) {
    astia_sigaction_t action = {0};
    action.handler  = (uintptr_t) attack_handler;
    action.flags    = ASTIA_SA_SIGINFO;
    action.restorer = (uintptr_t) signal_restorer;

    if (astia_sigaction(10 /* SIGUSR1 */, &action, 0) < 0)
        astia_exit(0xa5);

    if (astia_kill(astia_getpid(), 10) < 0)
        astia_exit(0xa6);

    /* The handler runs at this syscall's exit and exits itself; getting here
     * means the signal was never delivered. */
    astia_exit(0xa7);
}
#endif

/* ---- pty master/slave ------------------------------------------------
 * The SSH lane runs every command through a pseudo-terminal, so the pty
 * data path is exercised here without sshd: open /dev/ptmx, unlock it,
 * open the /dev/pts/N slave it publishes, then move bytes in both
 * directions and compare them.  The slave is switched to raw mode first so
 * the line discipline neither buffers bytes waiting for a newline nor
 * echoes them back into the master queue. */
static int same_bytes(const char* a, const char* b, unsigned long length) {
    for (unsigned long i = 0; i < length; ++i) {
        if (a[i] != b[i])
            return 0;
    }

    return 1;
}

/* A serviced request normally completes within a few yields.  Bound the wait
 * on both the monotonic clock and a yield count so a pty that never wakes its
 * waiter becomes a staged exit instead of a QEMU timeout. */
#define SQE_WAIT_NANOS  5000000000ull
#define SQE_WAIT_YIELDS 1000000ul
#define SQE_TIMED_OUT   (-1000L)

/* Tag of the cancel submitted when a wait times out.  Distinct from every
 * request tag the pty helpers use (0x900-0x904). */
#define SQE_CANCEL_TAG 0x9ff

/* A cancel settles promptly; bound its drain separately so the timeout path
 * cannot stall the staged exit for another full SQE wait. */
#define SQE_CANCEL_NANOS  500000000ull
#define SQE_CANCEL_YIELDS 100000ul

static unsigned long long monotonic_nanos(void) {
    astia_timespec now;

    now.tv_sec  = 0;
    now.tv_nsec = 0;

    if (astia_clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        return 0;

    return (unsigned long long) now.tv_sec * 1000000000ull +
           (unsigned long long) now.tv_nsec;
}

/* Submit a cancel for `target` and reap both its acknowledgement and the
 * target's own completion, so the timed-out request cannot complete later
 * against a reused SQ slot. */
static void cancel_sqe(astia_rings* ring, const astia_sqe* target) {
    const uint64_t target_tag = target->user_data;
    astia_sqe*     cancel     = astia_sqe_slot(ring);

    if (cancel == 0)
        return;

    cancel->op        = OP_CANCEL;
    cancel->flags     = 0;
    cancel->fd        = 0;
    cancel->op_flags  = 0;
    cancel->offset    = target_tag;
    cancel->address   = 0;
    cancel->length    = 0;
    cancel->aux       = 0;
    cancel->user_data = SQE_CANCEL_TAG;

    astia_sq_publish(ring, 1);

    if (astia_io_submit(ring, 1) < 0)
        return;

    const unsigned long long deadline = monotonic_nanos() + SQE_CANCEL_NANOS;

    int           target_done = 0;
    int           cancel_done = 0;
    unsigned long yields      = 0;

    while (!target_done || !cancel_done) {
        astia_cqe* cqe = astia_cq_peek(ring);

        if (cqe == 0) {
            if (yields++ >= SQE_CANCEL_YIELDS || monotonic_nanos() > deadline)
                return;

            astia_yield();
            continue;
        }

        if (cqe->user_data == target_tag)
            target_done = 1;
        else if (cqe->user_data == SQE_CANCEL_TAG)
            cancel_done = 1;
        else
            return; /* not ours: leave it queued */

        astia_cq_consume(ring, 1);
    }
}

/* Fill one SQE, publish it, kick the ring and wait for its completion. */
static long run_sqe(astia_rings* ring, astia_sqe* sqe) {
    if (sqe == 0)
        return -1;

    astia_sq_publish(ring, 1);

    if (astia_io_submit(ring, 1) < 0)
        return -1;

    const unsigned long long deadline = monotonic_nanos() + SQE_WAIT_NANOS;

    astia_cqe* cqe = 0;

    unsigned long yields = 0;

    while ((cqe = astia_cq_peek(ring)) == 0) {
        if (yields++ >= SQE_WAIT_YIELDS || monotonic_nanos() > deadline) {
            cancel_sqe(ring, sqe);
            return SQE_TIMED_OUT;
        }

        astia_yield();
    }

    const long result = cqe->result;

    astia_cq_consume(ring, 1);

    return result;
}

static long pty_open(astia_rings* ring, const char* path, uint32_t flags) {
    astia_sqe* sqe = astia_sqe_slot(ring);

    if (sqe == 0)
        return -1;

    sqe->op        = OP_OPENAT;
    sqe->flags     = 0;
    sqe->fd        = AT_FDCWD;
    sqe->op_flags  = flags;
    sqe->offset    = 0;
    sqe->address   = (uint64_t) (uintptr_t) path;
    sqe->length    = 0;
    sqe->aux       = 0;
    sqe->user_data = 0x900;

    return run_sqe(ring, sqe);
}

static long pty_ioctl(astia_rings* ring, int fd, uint64_t request, void* argument,
                      uint32_t size) {
    astia_sqe* sqe = astia_sqe_slot(ring);

    if (sqe == 0)
        return -1;

    sqe->op        = OP_IOCTL;
    sqe->flags     = 0;
    sqe->fd        = fd;
    sqe->op_flags  = 0;
    sqe->offset    = request;
    sqe->address   = (uint64_t) (uintptr_t) argument;
    sqe->length    = size;
    sqe->aux       = 0;
    sqe->user_data = 0x901;

    return run_sqe(ring, sqe);
}

static long pty_read(astia_rings* ring, int fd, void* buffer, uint32_t length) {
    astia_sqe* sqe = astia_sqe_slot(ring);

    if (sqe == 0)
        return -1;

    sqe->op        = OP_READ;
    sqe->flags     = 0;
    sqe->fd        = fd;
    sqe->op_flags  = 0;
    sqe->offset    = 0;
    sqe->address   = (uint64_t) (uintptr_t) buffer;
    sqe->length    = length;
    sqe->aux       = 0;
    sqe->user_data = 0x902;

    return run_sqe(ring, sqe);
}

/* Raw mode returns whatever is queued, so one read need not complete the
 * request: accumulate until the expected length arrives, a read fails, or the
 * bounded wait in run_sqe trips. */
static long pty_read_exact(astia_rings* ring, int fd, char* buffer, uint32_t length) {
    uint32_t done = 0;

    while (done < length) {
        const long got = pty_read(ring, fd, buffer + done, length - done);

        if (got <= 0)
            return got;

        done += (uint32_t) got;
    }

    return (long) done;
}

static long pty_write(astia_rings* ring, int fd, const void* buffer, uint32_t length) {
    astia_sqe* sqe = astia_sqe_slot(ring);

    if (sqe == 0)
        return -1;

    sqe->op        = OP_WRITE;
    sqe->flags     = 0;
    sqe->fd        = fd;
    sqe->op_flags  = 0;
    sqe->offset    = 0;
    sqe->address   = (uint64_t) (uintptr_t) buffer;
    sqe->length    = length;
    sqe->aux       = 0;
    sqe->user_data = 0x903;

    return run_sqe(ring, sqe);
}

static long pty_close(astia_rings* ring, int fd) {
    astia_sqe* sqe = astia_sqe_slot(ring);

    if (sqe == 0)
        return -1;

    sqe->op        = OP_CLOSE;
    sqe->flags     = 0;
    sqe->fd        = fd;
    sqe->op_flags  = 0;
    sqe->offset    = 0;
    sqe->address   = 0;
    sqe->length    = 0;
    sqe->aux       = 0;
    sqe->user_data = 0x904;

    return run_sqe(ring, sqe);
}

/* "/dev/pts/<index>" into a buffer of at least 32 bytes. */
static void pty_slave_path(char* buffer, int index) {
    static const char prefix[] = "/dev/pts/";

    unsigned long length = 0;

    for (; length < sizeof prefix - 1; ++length)
        buffer[length] = prefix[length];

    char digits[10];
    int  count = 0;

    do {
        digits[count++] = (char) ('0' + index % 10);
        index /= 10;
    } while (index != 0);

    while (count != 0)
        buffer[length++] = digits[--count];

    buffer[length] = '\0';
}

/* Returns 0 when the pty carried its data both ways and its lifecycle checks
 * passed, else the 1-based stage that failed (reported as exit 0x70 + stage). */
static int pty_check(astia_rings* ring) {
    static const char master_path[] = "/dev/ptmx";
    static const char down[]        = "master-to-slave";
    static const char up[]          = "slave-to-master";

    const long master = pty_open(ring, master_path, O_RDWR);

    if (master < 0)
        return 1;

    int unlock = 0;

    if (pty_ioctl(ring, (int) master, TIOCSPTLCK, &unlock, sizeof unlock) < 0)
        return 2;

    int index = -1;

    if (pty_ioctl(ring, (int) master, TIOCGPTN, &index, sizeof index) < 0 || index < 0)
        return 3;

    char slave_path[32];

    pty_slave_path(slave_path, index);

    const long slave = pty_open(ring, slave_path, O_RDWR);

    if (slave < 0)
        return 4;

    /* No libc here: clear the whole struct through a volatile pointer - the
     * padding included - without letting the compiler emit a memset call. */
    struct termios raw;

    volatile unsigned char* raw_bytes = (volatile unsigned char*) &raw;

    for (unsigned long i = 0; i < sizeof raw; ++i)
        raw_bytes[i] = 0;

    raw.c_cflag    = CS8 | CREAD | CLOCAL;
    raw.c_cc[VMIN] = 1;

    if (pty_ioctl(ring, (int) slave, TCSETS, &raw, sizeof raw) < 0)
        return 5;

    char buffer[32];

    if (pty_write(ring, (int) master, down, sizeof down - 1) !=
        (long) (sizeof down - 1))
        return 6;

    if (pty_read_exact(ring, (int) slave, buffer, sizeof down - 1) !=
            (long) (sizeof down - 1) ||
        !same_bytes(buffer, down, sizeof down - 1))
        return 7;

    if (pty_write(ring, (int) slave, up, sizeof up - 1) != (long) (sizeof up - 1))
        return 8;

    if (pty_read_exact(ring, (int) master, buffer, sizeof up - 1) !=
            (long) (sizeof up - 1) ||
        !same_bytes(buffer, up, sizeof up - 1))
        return 9;

    /* The window size set on the slave must read back unchanged. */
    struct winsize size;

    size.ws_row    = 24;
    size.ws_col    = 80;
    size.ws_xpixel = 0;
    size.ws_ypixel = 0;

    if (pty_ioctl(ring, (int) slave, TIOCSWINSZ, &size, sizeof size) < 0)
        return 10;

    struct winsize readback;

    readback.ws_row    = 0;
    readback.ws_col    = 0;
    readback.ws_xpixel = 0;
    readback.ws_ypixel = 0;

    if (pty_ioctl(ring, (int) slave, TIOCGWINSZ, &readback, sizeof readback) < 0 ||
        readback.ws_row != size.ws_row || readback.ws_col != size.ws_col ||
        readback.ws_xpixel != size.ws_xpixel || readback.ws_ypixel != size.ws_ypixel)
        return 11;

    if (pty_close(ring, (int) slave) < 0)
        return 12;

    if (pty_close(ring, (int) master) < 0)
        return 13;

    /* Hangup: with the last master closed, a slave read must report EOF/EIO
     * instead of parking (a park trips the bounded wait in run_sqe). */
    const long second_master = pty_open(ring, master_path, O_RDWR);

    if (second_master < 0)
        return 14;

    unlock = 0;

    if (pty_ioctl(ring, (int) second_master, TIOCSPTLCK, &unlock, sizeof unlock) < 0)
        return 15;

    index = -1;

    if (pty_ioctl(ring, (int) second_master, TIOCGPTN, &index, sizeof index) < 0 ||
        index < 0)
        return 16;

    pty_slave_path(slave_path, index);

    const long second_slave = pty_open(ring, slave_path, O_RDWR);

    if (second_slave < 0)
        return 17;

    if (pty_close(ring, (int) second_master) < 0)
        return 18;

    const long hangup = pty_read(ring, (int) second_slave, buffer, 1);

    /* EOF is 0 and a hung-up slave may also report EIO; anything else (the
     * bounded wait timing out, or another errno) is a failure. */
    if (hangup != 0 && hangup != -EIO)
        return 19;

    if (pty_close(ring, (int) second_slave) < 0)
        return 20;

    return 0;
}

void init_main(unsigned long* initial_stack) {
    const unsigned long argc = initial_stack[0];
    static const char greeting[] = "hello from ppc32 init\n";
    static const char tls_line[] = "ppc32 tls: main and thread copies ok\n";

    stack_top = (unsigned long) initial_stack;

    /* 0x50 + code: the native-word startup vector did not match the ABI. */
    const int stack_status = initial_stack_ok(initial_stack);

    if (stack_status != 0)
        astia_exit(0x50 + stack_status);

    /* 0x60 + stage: TLS did not resolve through the thread pointer in main or
     * in a created thread. */
    const int tls_status = tls_check();

    if (tls_status != 0)
        astia_exit(0x60 + tls_status);

    astia_rings* ring = 0;
    if (astia_io_setup(16, 0, &ring) < 0)
        astia_exit(1);

    if (emit(ring, greeting, sizeof greeting - 1, argc + 0x5a) < 0)
        astia_exit(2);

    live_ring = ring;

    if (emit(ring, tls_line, sizeof tls_line - 1, 0x713) < 0)
        astia_exit(4);

#if WITH_SIGNAL_HANDLER
    astia_sigaction_t action = {0};
#if WITH_RECURSIVE_HANDLER
    action.handler  = (uintptr_t) recursive_segv_handler;
#if WITH_NODEFER
    action.flags |= ASTIA_SA_NODEFER;
#endif
#if WITH_FORGED_SIGRETURN
    action.flags |= ASTIA_SA_SIGINFO;
#endif
#else
    action.handler  = (uintptr_t) segv_handler;
    action.flags    = ASTIA_SA_SIGINFO;
#endif
    action.restorer = (uintptr_t) signal_restorer;

    if (astia_sigaction(11 /* SIGSEGV */, &action, 0) < 0)
        astia_exit(5);
#endif

    busy_loop();

    thread_check();
    thread_cprologue_check();
    thread_mmap_cprologue_check();
    thread_mmap_stack_check();
    fork_check();
    mmap_check();
    cr_refill_check(ring);
    sign_extension_check(ring);

    const int random_status = random_check(ring);

    if (random_status != 0)
        astia_exit(random_status);

    /* 0x70 + stage: the pty data, window-size or hangup check at that stage
     * failed. */
    const int pty_status = pty_check(ring);

    if (pty_status != 0)
        astia_exit(0x70 + pty_status);

    static const char pty_line[] = "ppc32: pty master/slave data ok\n";

    if (emit(ring, pty_line, sizeof pty_line - 1, 0x720) < 0)
        astia_exit(0x7e);

#if WITH_THREAD_STRESS
    thread_stress_check();

    static const char stress_line[] = "ppc32: thread stress ok\n";

    if (say(stress_line, sizeof stress_line - 1) < 0)
        astia_exit(0x5c);

    astia_exit(0x58);
#elif WITH_SIGRETURN_ATTACK
    sigreturn_attack_check();
#elif WITH_SIGNAL_HANDLER
    syscall_signal_check();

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
    .tdata  : { *(.tdata .tdata.*) }
    .tbss   : { *(.tbss .tbss.*) }
    .bss    : { *(.bss .bss.*) *(COMMON) }
}
EOF

compile=(
    --target=powerpc-unknown-eabi -m32 -mbig-endian -mno-altivec -mno-vsx
    -ffreestanding -fno-builtin -fno-pic -fno-pie -O2
    -I"${PORT_ROOT}/include" -I"${PORT_ROOT}/include/arch/ppc"
)
clang "${compile[@]}" -c "$work/init.S" -o "$work/init_start.o"

# One QEMU boot per case: the same fixture built for one signal mode.
#   handler:   a SIGSEGV handler runs, checks its siginfo/context and exits 66;
#   none:      no handler, so the default action terminates the crash;
#   recursive: the SIGSEGV handler faults again and must die by the default
#              action after exactly one entry;
#   nodefer:   the same, with SA_NODEFER: the handler re-enters but the
#              fault-nesting bound still terminates it after a fixed count;
#   nested:    nodefer plus an ordinary signal that returns through sigreturn
#              inside the fault handler (must not release the bound);
#   forged:    nodefer plus a sigreturn of the saved fault context with its
#              fault marker cleared (must not release the bound either);
#   attack:    the SIGUSR1 handler forges its saved context (supervisor MSR,
#              then a kernel NIP), calls sigreturn and must get -EFAULT back
#              instead of the forged image being restored.
# $3 is the termination line, $4 the exact number of times the LAST extra
# pattern must appear (0: no count check); remaining arguments are extra
# patterns the serial log must contain.
run_case() {
    local name="$1" mode="$2" expected="$3" extra_count="${4:-0}"
    shift 4
    local case_dir="$work/case-$name"
    local handler=0 recursive=0 attack=0 nodefer=0 nested_signal=0 forged=0 stress=0
    local nested_guard=0
    local pci=0

    case "$mode" in
        handler) handler=1 ;;
        pci) handler=1; pci=1 ;;
        recursive) handler=1; recursive=1 ;;
        nodefer) handler=1; recursive=1; nodefer=1 ;;
        nested) handler=1; recursive=1; nodefer=1; nested_signal=1 ;;
        forged) handler=1; recursive=1; nodefer=1; forged=1 ;;
        attack) attack=1 ;;
        stress) stress=1 ;;
        nested-guard) nested_guard=1 ;;
        none) ;;
        *) port_die "unknown signal mode: $mode" ;;
    esac

    mkdir -p "$case_dir/root/sbin" "$case_dir/root/dev" "$case_dir/root/tmp"

    if [[ "$pci" -eq 1 ]]; then
        mkdir -p "$case_dir/root/mod"
        rtl_module=$(find "$PORT_BUILD_DIR/modules/rtl8139" -name rtl8139.km -print -quit 2>/dev/null || true)
        [[ -f "$rtl_module" ]] || port_die "rtl8139 module was not built"
        cp "$rtl_module" "$case_dir/root/mod/rtl8139.km"
    fi

    clang "${compile[@]}" -DWITH_SIGNAL_HANDLER="$handler" \
        -DWITH_RECURSIVE_HANDLER="$recursive" -DWITH_NODEFER="$nodefer" \
        -DWITH_NESTED_SIGNAL="$nested_signal" -DWITH_FORGED_SIGRETURN="$forged" \
        -DWITH_SIGRETURN_ATTACK="$attack" -DWITH_THREAD_STRESS="$stress" \
        -DWITH_NESTED_GUARD_PROBE="$nested_guard" \
        -c "$work/init.c" -o "$case_dir/init.o"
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
        $PORT_QEMU_MACHINE -m "$PORT_QEMU_MEMORY" -display none -monitor none -no-reboot -nic none
        -serial "file:$case_dir/serial.log"
        -initrd "$case_dir/initrd.cpio"
    )

    if [[ "$pci" -eq 1 ]]; then
        PORT_QEMU_ARGS+=(-device rtl8139,netdev=net0 -netdev user,id=net0)
    fi

    port_run_qemu

    if [[ "$nested_guard" -eq 1 ]]; then
        port_require_pattern 'init launched pid=1'
        port_require_pattern 'thread: ppc32 user thread running'
        port_require_marker 'ASTIA PPC PANIC: NESTED EXCEPTION'
        port_require_pattern '^nested-outer: exception=0x0[2d] srr0=0x[0-9a-f]{8} srr1=0x[0-9a-f]{8}$'
        port_require_pattern '^nested-inner: exception=0x06 srr0=0x[0-9a-f]{8} srr1=0x[0-9a-f]{8} esr=0x[0-9a-f]{8} dear=0x[0-9a-f]{8}$'
        port_require_marker 'ASTIA PPC PANIC: NESTED EXCEPTION HALT'
        port_reject_pattern 'fault: exception='
        return
    fi

    # The FDT handoff reaches boot_info and the initrd VFS mounts it.
    port_require_pattern '^initrd: base=0x[0-9a-f]+ size=0x[0-9a-f]+$'
    port_require_pattern 'fs::initrd: raw container,'
    # The kernel opened /sbin/init, accepted the ELF32 executable, built the
    # user stack and ran it in problem state: the fixture's AIO write reaches
    # the console.
    port_require_pattern 'init launched pid=1'
    port_require_pattern 'hello from ppc32 init'
    # r13 addressed the TCB header, PT_TLS landed at TP + 16 in the main
    # thread, and a created thread read and wrote its own cloned copy.
    port_require_pattern 'ppc32 tls: main and thread copies ok'
    # The timer preempts the busy loop under the process PID.
    port_require_pattern 'sched: preempted user context tick=[0-9]+ pid=[1-9][0-9]*'
    port_require_pattern 'sched: timer interrupt scope ok'
    # context_prepare_user_start entered a second user thread with the argument
    # the creator passed, on the creator's stack; it exited through thread_exit.
    port_require_pattern 'thread: ppc32 user thread running'
    # context_prepare_fork resumed a child process inside fork() with its own
    # pid, the parent callee-saved register image and a private (copy-on-write)
    # address space; the parent reaped it and read its unchanged marker.
    port_require_pattern 'fork: ppc32 child running'
    port_require_pattern 'init: ppc32 fork child and thread ok'
    # A guarded TLB refill (IVOR13) returned with the interrupted CR0 intact:
    # the vector's nesting guard compares before it saves CR, so a clobbered
    # CR0 mispredicts the first branch after the faulting load.
    port_require_pattern 'ppc32: CR preserved across TLB refill'
    # A negative 32-bit syscall argument reached a 64-bit signed handler
    # parameter sign-extended (mmap length -4096 was EINVAL, not ENOMEM).
    port_require_pattern 'ppc32: negative syscall argument sign-extended'
    # The CSPRNG seeded from QEMU's /chosen/rng-seed: getrandom returned a
    # full-length, nonzero buffer instead of EAGAIN.
    port_require_pattern 'ppc32: getrandom ok'
    # /dev/ptmx opened, the slave /dev/pts/N was unlocked and opened, and
    # bytes crossed the pty both ways (master -> slave, slave -> master)
    # intact: the SSH PTY path's kernel half needs no sshd.
    port_require_pattern 'ppc32: pty master/slave data ok'
    port_require_pattern "$expected"

    if [[ "$pci" -eq 1 ]]; then
        # The e500 host bridge and the RTL8139 are the two functions the
        # kernel must find through the indirect CF8/CFC pair in CCSR.
        port_require_pattern 'hw::pci: enumerated 2 function\(s\)'
        # 00:01.0 INTA# (slot 1 on the root bus) resolves through the FDT
        # interrupt-map to MPIC source 2 and is routed as a real INTx line
        # (not the polled fallback).
        port_require_pattern 'pci::intx: source=2 line=2'
        # The boot-time MPIC probe raised a software IPI, took IVOR4, read the
        # vector from IACK, dispatched the line and cleared it with EOI; the
        # post-EOI IACK read is the spurious vector.  The source register
        # readback (enabled/masked IVPR) is on the same line.
        port_require_pattern 'mpic: probe=1 ack=0x0032 spurious=0xffff'
        # QEMU keeps the polarity bit but consumes the sense bit on write,
        # so the readback carries priority+vector only.
        port_require_pattern 'enabled=0x00080032 masked=0x80080032'
        # The driver matched vendor 0x10ec/device 0x8139, mapped its BAR and
        # claimed the interrupt.
        port_require_pattern 'rtl8139: probe ok'
        port_require_pattern 'mod: mod/rtl8139.km rc=0'
    fi

    local extra
    for extra in "$@"; do
        port_require_pattern "$extra"
    done

    if [[ "$extra_count" -gt 0 ]]; then
        # Pattern count, not exact-line: the UART console turns the written
        # newline into CRLF.
        local actual
        actual="$(grep -Ec "$extra" "$PORT_LOG" || true)"
        [[ "$actual" -eq "$extra_count" ]] ||
            port_die "pattern '$extra' appeared $actual times, expected $extra_count"
    fi

    port_reject_pattern 'fault: exception='
    port_reject_pattern 'user context entry not implemented'
    port_reject_pattern 'unable to launch init'
}

# Case 1: an installed SIGSEGV handler runs in user mode, writes its own line
# through the ring and exits with a status only it can produce.  Before that,
# a SIGUSR1 delivered at syscall exit runs its handler in user mode (the
# handler makes syscalls) and returns through sigreturn into the interrupted
# flow, with the registers the handler overwrote restored from the saved
# context (asserted in the fixture: r0/r2/r9-r12/CTR/XER).
run_case handler handler 'init exited pid=1 status=16896' 0 \
    'ppc32: SIGSEGV handler ran' \
    'ppc32: syscall-exit signal handler syscall ok' \
    'ppc32: syscall-exit signal returned'

# Case 2: no handler, and the crash uses an unmapped stack pointer, so the
# kernel must have switched stacks before the default SIGSEGV action
# terminated the process cleanly (status 11).
run_case default none 'init exited pid=1 status=11' 0

# Case 3: the handler faults again while SIGSEGV is blocked.  The second fault
# must take the default action (status 11), and the handler line must appear
# exactly once - a repeated line means delivery recursed into the handler
# instead of terminating.
run_case recursive recursive 'init exited pid=1 status=11' 1 \
    'ppc32: recursive SIGSEGV handler ran'

# Case 4: the same handler with SA_NODEFER.  SIGSEGV is not blocked, so the
# handler re-enters itself; the kernel's fault-nesting bound must take the
# default action (status 11) after ASTIA_MAX_NESTED_FAULTS (3) entries.  The
# exact count proves the bound fired before the user stack ran out.
run_case nodefer nodefer 'init exited pid=1 status=11' 3 \
    'ppc32: recursive SIGSEGV handler ran'

# Case 5: while the SA_NODEFER SIGSEGV handler runs, an ordinary SIGUSR1
# handler is delivered and returns through sigreturn.  That return must
# restore the depth recorded at its own delivery, not release the fault frame
# below it: the fault chain still terminates at the cap (3 entries).
run_case nested nested 'init exited pid=1 status=11' 3 \
    'ppc32: recursive SIGSEGV handler ran'

# Case 6: the handler clears the fault marker in its user-writable saved
# context and sigreturns it.  The kernel-side frame record still holds the
# post-delivery depth, so the attempt cannot decrement the bound either: the
# chain still terminates at the cap (3 entries), not at stack exhaustion.
run_case forged forged 'init exited pid=1 status=11' 3 \
    'ppc32: recursive SIGSEGV handler ran'

# Case 7: the handler forges its own signal context and calls sigreturn with
# it.  A zero srr1 would resume in supervisor state with the MMU off, and a
# kernel srr0 would resume at kernel text; both must be refused with -EFAULT
# (the handler keeps running and exits 0xa4), never restored.
run_case attack attack 'init exited pid=1 status=41984' 0 \
    'ppc32: forged sigreturn refused'

# Case 8: the #584 stress: two C-prologue threads on one lazy MAP_STACK
# mapping, each faulting a dozen pages in through a deep chain while the
# decrementer preempts them.  A hang here is bounded by the QEMU timeout and
# then fails on the missing exit line, so the case reports a regression
# instead of wedging the smoke.  Exit 0x58 is the stress-only status.
run_case stress stress 'init exited pid=1 status=22528' 0 \
    'ppc32: thread stress ok'

# Case 9: a scheduled user thread faults while its user stack is unmapped.
# The test-only vector probe faults again before the first frame is pushed.
# The nested reporter must use the scheduler-installed SPRG3 stack; using the
# interrupted SPRG1 stack would fault before producing the nested diagnostic.
run_case nested-guard nested-guard '' 0

# Case 10: PCI host bridge with a real NIC.  QEMU ppce500 with an RTL8139 on the
# bus: the kernel must reach config space through the e500 indirect CF8/CFC
# pair in CCSR, enumerate the function, route its INTx through the MPIC and
# bind the loadable RTL8139 driver.  The signal fixture is case 1's, so a
# regression in either subsystem still names its own assertion.
run_case pci pci 'init exited pid=1 status=16896' 0 \
    'ppc32: SIGSEGV handler ran' \
    'ppc32: syscall-exit signal handler syscall ok' \
    'ppc32: syscall-exit signal returned'

port_pass
