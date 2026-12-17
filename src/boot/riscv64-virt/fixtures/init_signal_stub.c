/*
 * Bring-up /sbin/init that exercises signal delivery on RISC-V 64-bit.
 *
 * Installs a SIGUSR1 handler, raises the signal on itself, and the handler
 * exits with status 7.  The kernel should log "init exited ... status=1792"
 * (7 << 8), which proves handler entry and the syscall return image.
 */

#include <stdint.h>

typedef struct {
    uintptr_t handler;
    uint32_t  mask;
    uint32_t  flags;
    uintptr_t restorer;
} sigaction_t;

static inline long syscall3(long nr, long a0, long a1, long a2) {
    register long a7 __asm__("a7") = nr;
    register long r0 __asm__("a0") = a0;
    register long r1 __asm__("a1") = a1;
    register long r2 __asm__("a2") = a2;

    __asm__ volatile("ecall" : "+r"(r0) : "r"(r1), "r"(r2), "r"(a7) : "memory");

    return r0;
}

static void restorer(void) {
    syscall3(29, 0, 0, 0); /* SYS_SIGRETURN */

    for (;;) {
    }
}

static void handler(int signo) {
    (void) signo;

    syscall3(8, 7, 0, 0); /* SYS_EXIT(7): the handler was entered */

    for (;;) {
    }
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
    }
}
