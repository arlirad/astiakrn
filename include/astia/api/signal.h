#pragma once

#include <astia/api/signal_stack.h>

#include <stdint.h>

/* User-facing signal disposition ABI. */
typedef struct astia_sigaction {
    uintptr_t handler; /* ASTIA_SIG_DFL, ASTIA_SIG_IGN, or function address */
    uint32_t  mask;
    uint32_t  flags;
    uintptr_t restorer;
} astia_sigaction_t;

typedef struct astia_siginfo {
    int32_t   signo;
    int32_t   errno_value;
    int32_t   code;
    int32_t   pid;
    uint32_t  uid;
    int32_t   status;
    uintptr_t addr;
} astia_siginfo_t;

typedef struct astia_x86_64_signal_context {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15, rbp;
    uint64_t rip, rsp, rflags;
    uint32_t blocked;
    uint32_t reserved;
    uint64_t fault_rip;
} astia_x86_64_signal_context_t;

/* Matches the kernel's 22-word syscall_return prefix, followed by the
   signal bookkeeping the AArch64 fault path adds. */
typedef struct astia_aarch64_signal_context {
    uint64_t mode;
    uint64_t x0, x1, x2, x3, x4, x5;
    uint64_t elr, spsr, sp;
    uint64_t x19, x20, x21, x22, x23, x24, x25, x26, x27, x28;
    uint64_t x29, x30;
    uint64_t tpidr;
    uint64_t blocked;
    uint64_t flags;
    uint64_t fault_elr;
} astia_aarch64_signal_context_t;

#define ASTIA_SIG_DFL ((uintptr_t) 0)
#define ASTIA_SIG_IGN ((uintptr_t) 1)
#define ASTIA_SA_ONSTACK 1
#define ASTIA_SA_NOCLDWAIT 2
#define ASTIA_SA_SIGINFO 4
#define ASTIA_SA_NOCLDSTOP 8
#define ASTIA_SA_RESTART 0x10000000
#define ASTIA_SA_NODEFER 0x40000000
#define ASTIA_SA_RESETHAND 0x80000000u

#define ASTIA_CLD_EXITED 1
#define ASTIA_CLD_KILLED 2
#define ASTIA_CLD_DUMPED 3
#define ASTIA_CLD_STOPPED 5
#define ASTIA_CLD_CONTINUED 6
#define ASTIA_SI_USER 0
#define ASTIA_SEGV_MAPERR 1
#define ASTIA_SEGV_ACCERR 2

#define ASTIA_SIGAIO 16
enum {
    ASTIA_SIG_BLOCK   = 0,
    ASTIA_SIG_UNBLOCK = 1,
    ASTIA_SIG_SETMASK = 2,
};
