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

#include <astia/arch/signal_context.h>

#define ASTIA_SIG_DFL ((uintptr_t) 0)
#define ASTIA_SIG_IGN ((uintptr_t) 1)

/* Fault signals (SEGV, BUS, ILL, FPE, TRAP, ...) are synchronous: unlike a
 * signal sent with kill, one raised by a fault cannot wait for an unblock and
 * cannot be discarded by an ignore.  When a fault's signal is blocked, or its
 * disposition is ASTIA_SIG_IGN or ASTIA_SIG_DFL, the kernel takes the
 * signal's default action - for the memory and arithmetic faults, terminating
 * the process.  A handler therefore cannot make a fault non-fatal by ignoring
 * its signal, and the automatic mask blocks a signal while its own handler
 * runs.
 *
 * ASTIA_SA_NODEFER omits that automatic block, so a faulting handler can
 * re-enter itself.  The kernel bounds the nesting to
 * ASTIA_MAX_NESTED_FAULTS fault handler frames per thread; the next fault
 * takes the default action.  The bound is a safety net, not a contract:
 * programs must not rely on how many re-entries they get.  A successful
 * sigreturn releases the frame's slot. */
#define ASTIA_MAX_NESTED_FAULTS 3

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
