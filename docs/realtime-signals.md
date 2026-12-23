# Realtime signals

Astia implements the POSIX realtime signal extension on top of the classic
1..31 namespace. The public ABI lives in `include/astia/api/signal.h`; the
kernel state machine is `signal_state` in `src/ipc/signal.hpp`.

## Compatibility

This extension changes the signal ABI in place: `astia_sigset_t` gained the
`rt_mask` word, the namespace grew to 64, and `sigaction`/`siginfo` carry the
realtime metadata. It is a **hard, unversioned ABI break** - there is no
version negotiation or compatibility shim. The kernel and the libc must ship
together, and old initrds (or any userland built against the previous ABI)
are incompatible and must be rebuilt.

## Namespace

Realtime signals are `ASTIA_SIGRTMIN..ASTIA_SIGRTMAX` = 34..64 (31 numbers).
32 and 33 stay reserved, following the conventional libc split. Signal 0
remains the `kill(pid, 0)` probe and is never pending. Realtime signals are
ordinary catchable signals: a disposition can be installed with `sigaction`,
they are subject to the blocked mask, and their default action is termination.

## Signal sets

`astia_sigset_t` carries both halves of the namespace:

- `mask` - classic set, bit `n` is signal `n` (1..31).
- `rt_mask` - realtime set, bit `n` is signal `ASTIA_SIGRTMIN + n`.

The two halves are independent and never overlap. The kernel keeps them as
two 32-bit masks: `signal_mask` (classic) and `rt_signal_mask` (realtime).
`signal_bit()` returns 0 for a realtime number, so classic-only code cannot
silently compute a bogus bit; `rt_signal_bit()` is the realtime counterpart.

The saved user signal context of every port still carries only the classic
mask. That is deliberate: the realtime half of a handler frame's mask is
recorded in the kernel-owned `signal_frame_records` and restored by
`sigreturn`, so a port ABI does not grow and a user-writable context cannot
forge it.

## Queuing

A classic signal keeps one pending bit and one metadata record: a later send
replaces the earlier payload. A realtime signal queues instead:

- Every send appends one instance carrying its own `signal_info` (including
  `si_value`, `si_code`, sender pid/uid, and the signal number).
- Instances of the same number are delivered FIFO.
- Across numbers, the lowest-numbered pending signal is delivered first.
  Classic numbers are lower than every realtime number, so an unblocked
  classic signal is chosen before a realtime one.
- Taking one instance leaves the other instances and their payloads pending.
- A queue holds `resource_limits::queue::queued_signals` instances per target
  (thread or process). A send that finds it full fails with `EAGAIN`
  (`sigqueue`) or reports failure to its caller (`kill` of a realtime signal).
- Setting a disposition to `SIG_IGN` discards every queued instance of that
  number; installing a handler or `SIG_DFL` leaves them queued.

Process-directed sends (`kill`, `sigqueue`) queue in the process's
`signal_state`; thread-directed sends (`thread_kill`) queue in that thread's.
Delivery checks the thread's queue first, then the process's, applying the
servicing thread's blocked masks to both.

## Pending and blocking

`sigpending` reports presence, never multiplicity: the classic half is
`(thread pending | process pending) & blocked`, the realtime half is the same
formula over the realtime masks. `sigprocmask`, `sigwait`, `sigsuspend`, and
`sigtimedwait` operate on the full `astia_sigset_t`; the kernel masks off
realtime bits outside 34..64.

## sigqueue

`sigqueue(pid, signal, value)` is `kill` with a payload. It uses the same pid
selector (`>0` one process, `0` the caller's group, `-1` every permitted
process, `<-1` the named group), the same credential check, and the same
wakeups. The queued `si_code` is `ASTIA_SI_QUEUE` and `si_value` carries the
pointer-sized `astia_sigval_t` word. `sigqueue` rejects signal 0.

## Waiting

`sigwaitinfo` is `sigtimedwait` with no timeout. A wait consumes the lowest
matching pending signal, classic or realtime, and returns its queued
`astia_siginfo_t` (`si_signo`, `si_code`, `si_value`, sender, ...). A signal
outside the requested set is not consumed. Expiry returns `-EAGAIN`, an
unrelated unblocked signal interrupts with `-EINTR`. The wait registers with
the process's signal-waiter registry before scanning pending state, and the
send path publishes a wake to that registry after queuing, so a signal that
arrives between the scan and the park is not lost.

## Limits

- 31 realtime numbers; 32 and 33 are not addressable.
- `queued_signals` instances per target queue, shared by every realtime number
  of that target (it is not 32 per signal).
- `si_value` is pointer-sized: 64 bits on 64-bit ports, 32 bits on ILP32.
