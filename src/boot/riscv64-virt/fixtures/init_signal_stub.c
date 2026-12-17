/*
 * Bring-up /sbin/init that exercises signal delivery on RISC-V 64-bit.
 *
 * Installs a SIGUSR1 handler, raises the signal on itself, and the handler
 * returns through the restorer, which first retries SYS_SIGRETURN with
 * sstatus.SPP forced to 1 (the kernel must reject it) and then issues the
 * real SYS_SIGRETURN with the context pointer from the signal frame (sp + 8).
 * After the resumed _start sees the handler ran, it exits 8: the kernel
 * should log "init exited ... status=2048" (8 << 8), proving handler entry,
 * the syscall return image, sigreturn and the privileged-return rejection.
 */

#include <stdint.h>

typedef struct {
    uintptr_t handler;
    uint32_t  mask;
    uint32_t  flags;
    uintptr_t restorer;
} sigaction_t;

static volatile int handled;

static inline long syscall1(long nr, long a0) {
    register long a7 __asm__("a7") = nr;
    register long r0 __asm__("a0") = a0;

    __asm__ volatile("ecall" : "+r"(r0) : "r"(a7) : "memory");

    return r0;
}

static inline long syscall3(long nr, long a0, long a1, long a2) {
    register long a7 __asm__("a7") = nr;
    register long r0 __asm__("a0") = a0;
    register long r1 __asm__("a1") = a1;
    register long r2 __asm__("a2") = a2;

    __asm__ volatile("ecall" : "+r"(r0) : "r"(r1), "r"(r2), "r"(a7) : "memory");

    return r0;
}

__attribute__((naked)) static void restorer(void) {
    __asm__ volatile(
        /* The kernel enters the restorer with sp = context - 8 and no
           prologue may run before this. */
        "addi a0, sp, 8\n"
        /* Attack: claim an S-mode return in the user-supplied sstatus.
           Validation must reject this context. */
        "ld t0, 64(a0)\n"
        "ori t0, t0, 0x100\n"
        "sd t0, 64(a0)\n"
        "li a7, 29\n" /* SYS_SIGRETURN */
        "ecall\n"
        /* The rejected attempt must come back with -EFAULT; anything else
           means the bad context was applied. */
        "li t0, -14\n"
        "bne a0, t0, 8f\n"
        /* Resume for real with the untouched context. */
        "addi a0, sp, 8\n"
        "ld t0, 64(a0)\n"
        "andi t0, t0, -257\n"
        "sd t0, 64(a0)\n"
        "li a7, 29\n"
        "ecall\n"
        /* Only an error returns here. */
        "li a0, 21\n"
        "li a7, 8\n" /* SYS_EXIT */
        "ecall\n"
        "8: li a0, 31\n"
        "li a7, 8\n"
        "ecall\n"
        "1: j 1b\n");
}

static void handler(int signo) {
    (void) signo;

    handled = 1;
}

void _start(void) {
    sigaction_t action = {(uintptr_t) handler, 0, 0, (uintptr_t) restorer};

    if (syscall3(21, 10, (long) &action, 0) < 0) /* SYS_SIGACTION(SIGUSR1) */
        syscall3(8, 11, 0, 0);

    const long pid = syscall3(10, 0, 0, 0); /* SYS_GETPID */

    if (syscall3(20, pid, 10, 0) < 0) /* SYS_KILL(self, SIGUSR1) */
        syscall3(8, 12, 0, 0);

    for (;;) {
        syscall3(9, 0, 0, 0); /* SYS_YIELD */

        if (handled)
            syscall3(8, 8, 0, 0); /* handler returned through sigreturn */
    }
}
