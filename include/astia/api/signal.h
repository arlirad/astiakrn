#pragma once

#include <astia/api/signal_stack.h>

#include <stdint.h>

/* Signal namespace.
 *
 * Classic signals are 1..31, exactly as before.  Realtime signals are
 * ASTIA_SIGRTMIN..ASTIA_SIGRTMAX (34..64); 32 and 33 stay reserved so the
 * range follows the conventional libc layout.  Signal 0 is the kill(pid, 0)
 * liveness probe and is never pending.
 *
 * Queuing semantics: a classic signal has at most one pending instance per
 * target and a later send replaces its metadata.  A realtime signal queues:
 * every send adds one instance carrying its own astia_siginfo_t (including
 * si_value), up to the target's queue limit.  Instances of one signal number
 * are delivered FIFO; across numbers the lowest number is delivered first.
 * A send that finds the queue full fails with EAGAIN.
 *
 * ABI: this is a hard, unversioned break - astia_sigset_t grew rt_mask and
 * the namespace grew to 64 - so kernel and libc must ship together, and old
 * initrds (built against the previous ABI) are incompatible. */
#define ASTIA_SIGRTMIN 34
#define ASTIA_SIGRTMAX 64
#define ASTIA_SIGRT_COUNT (ASTIA_SIGRTMAX - ASTIA_SIGRTMIN + 1)

/* Instances one target (thread or process) may have queued at once, shared by
 * every realtime number of that target; the kernel's SIGQUEUE_MAX.  A send
 * past it fails with EAGAIN.  The kernel asserts this equals its internal
 * queue policy. */
#define ASTIA_SIGQUEUE_MAX 32

/* Payload carried by sigqueue() and reported as si_value.  The union is
 * pointer-sized: sival_int is meaningful through its low 32 bits,
 * sival_ptr is the whole word. */
typedef union astia_sigval {
    int32_t   sival_int;
    uintptr_t sival_ptr;
} astia_sigval_t;

/* A signal set spanning both namespaces.
 *
 * `mask` is the classic set: bit n is signal n, n in 1..31.
 * `rt_mask` is the realtime set: bit n is signal ASTIA_SIGRTMIN + n,
 * n in 0..ASTIA_SIGRT_COUNT-1.  Bits for signals outside a range are
 * ignored, and the two halves are independent: a signal lives in exactly
 * one of them. */
typedef struct astia_sigset {
    uint32_t mask;
    uint32_t rt_mask;
} astia_sigset_t;

/* User-facing signal disposition ABI. */
typedef struct astia_sigaction {
    uintptr_t      handler; /* ASTIA_SIG_DFL, ASTIA_SIG_IGN, or function address */
    astia_sigset_t mask;
    uint32_t       flags;
    uintptr_t      restorer;
} astia_sigaction_t;

/* The addr field is a fault address, a child status carrier, or zero.
 * value is the sigqueue payload for a queued realtime signal and zero for
 * every other source. */
typedef struct astia_siginfo {
    int32_t        signo;
    int32_t        errno_value;
    int32_t        code;
    int32_t        pid;
    uint32_t       uid;
    int32_t        status;
    uintptr_t      addr;
    astia_sigval_t value;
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
 * programs must not rely on how many re-entries they get. */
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
/* si_code for signals a process sent: USER from kill(), QUEUE from
 * sigqueue() with a payload, TKILL from thread_kill().  Timer and AIO
 * sources keep the conventional negative slots for future use. */
#define ASTIA_SI_USER 0
#define ASTIA_SI_QUEUE (-1)
#define ASTIA_SI_TIMER (-2)
#define ASTIA_SI_MESGQ (-3)
#define ASTIA_SI_ASYNCIO (-4)
#define ASTIA_SI_SIGIO (-5)
#define ASTIA_SI_TKILL (-6)
#define ASTIA_SEGV_MAPERR 1
#define ASTIA_SEGV_ACCERR 2

#define ASTIA_SIGAIO 16
enum {
    ASTIA_SIG_BLOCK   = 0,
    ASTIA_SIG_UNBLOCK = 1,
    ASTIA_SIG_SETMASK = 2,
};
