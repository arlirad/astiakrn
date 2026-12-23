/*
 * Syscall-level realtime-signal fixture for the riscv64 VM.
 *
 * Runs as /sbin/init (pid 1).  It blocks the two RT signals it uses and then
 * checks, through the real syscall ABI:
 *   1. sigqueue's payload comes back in si_value;
 *   2. sigtimedwait delivers the lowest pending RT number first and keeps
 *      instances of the same number FIFO;
 *   3. a full RT queue answers -EAGAIN, and draining returns every queued
 *      payload in order with nothing left behind.
 *
 * The ABI has no synchronous write syscall, so the result rides on the exit
 * status printed by the kernel's reap line: 0x50 | bits, with
 *   bit 0 - si_value round trip,
 *   bit 1 - priority order and same-number FIFO,
 *   bit 2 - EAGAIN on a full queue plus a clean FIFO drain.
 * All checks passing is status 0x57 (87).
 */

#include <astia/api/errno.h>
#include <astia/api/signal.h>
#include <astia/api/syscalls.h>

#include <stdbool.h>
#include <stddef.h>

// The fixture speaks the RT ABI through raw syscalls only (no libc), so pin
// the layout it was written against: a drift breaks the build, not the boot.
_Static_assert(sizeof(astia_sigset_t) == 2 * sizeof(uint32_t),
               "sigset is the classic mask plus the realtime mask");
_Static_assert(sizeof(astia_sigval_t) == sizeof(uintptr_t), "sigval is pointer-sized");
_Static_assert(offsetof(astia_siginfo_t, value) == 32,
               "riscv64 siginfo carries the sigqueue payload at offset 32");

#define CHECK_VALUE 0x01
#define CHECK_ORDER 0x02
#define CHECK_QUEUE 0x04

#define RESULT_BASE 0x50

static unsigned result = 0;

static astia_siginfo_t info;
static astia_siginfo_t first;
static astia_siginfo_t second;
static astia_siginfo_t third;

static astia_sigset_t rt_set(int first_signal, int second_signal) {
    astia_sigset_t set;

    set.mask    = 0;
    set.rt_mask = (1u << (first_signal - ASTIA_SIGRTMIN)) |
                  (1u << (second_signal - ASTIA_SIGRTMIN));

    return set;
}

static long wait_signal(const astia_sigset_t* set, astia_siginfo_t* sink) {
    const astia_timespec timeout = {0, 0};

    return astia_sigtimedwait(set, sink, &timeout);
}

static long queue_signal(int pid, int signal, int value) {
    astia_sigval_t payload;

    payload.sival_ptr = (uintptr_t) value;

    return astia_sigqueue(pid, signal, payload);
}

void _start(void) {
    const int high = ASTIA_SIGRTMIN + 2;
    const int low  = ASTIA_SIGRTMIN;

    const astia_sigset_t set = rt_set(low, high);

    const long pid = astia_getpid();

    if (astia_sigprocmask(ASTIA_SIG_BLOCK, &set, 0) != 0)
        astia_exit(RESULT_BASE);

    // 1) The sigqueue payload survives the pending queue.
    if (queue_signal(pid, low, 0x1234) == 0 && wait_signal(&set, &info) == low &&
        info.value.sival_int == 0x1234)
        result |= CHECK_VALUE;

    // 2) Lowest RT number first; same number keeps FIFO order.
    if (queue_signal(pid, high, 1) == 0 && queue_signal(pid, high, 2) == 0 &&
        queue_signal(pid, low, 3) == 0 && wait_signal(&set, &first) == low &&
        first.value.sival_int == 3 && wait_signal(&set, &second) == high &&
        second.value.sival_int == 1 && wait_signal(&set, &third) == high &&
        third.value.sival_int == 2)
        result |= CHECK_ORDER;

    // 3) Fill the queue, expect EAGAIN, then drain every payload in order.
    long count = 0;
    long send  = 0;

    while (true) {
        send = queue_signal(pid, low, (int) count);
        if (send != 0)
            break;

        ++count;
    }

    bool drained = count == ASTIA_SIGQUEUE_MAX;

    for (long index = 0; index < count; ++index) {
        if (wait_signal(&set, &info) != low || info.value.sival_int != index) {
            drained = false;

            break;
        }
    }

    if (send == -EAGAIN && drained && wait_signal(&set, &info) == -EAGAIN)
        result |= CHECK_QUEUE;

    astia_exit(RESULT_BASE | (int) result);
}
