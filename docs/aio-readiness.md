# AIO readiness and wakeup path

This document follows one asynchronous I/O operation from submission to
completion wakeup through the kernel AIO engine, and lists every hop where a
wakeup can be lost.  It ends by placing the open AIO issues on that map.

It covers the astiakrn side end to end and the astialibc half of the
completion protocol where the two must agree.  It does not cover the
filesystem or device internals behind `file::poll()`/`submit()`.

Sources: astiakrn `main` and astialibc `main`.  Line numbers are for those
trees and move as the files change; the named function is the stable anchor.

## 1. Model

There are no synchronous read/write syscalls: every blocking operation is an
SQE on an I/O ring (`include/astia/api/aio.h:11-14`).  The ring is a shared
mapping; the kernel caches the geometry it validated at setup and never trusts
the shared header for addressing (`src/io/aio/ring_layout.hpp:8-10`).

A ring slot is **process-owned**, not thread-owned: `io_setup()` records the
owning process, and any thread of that process may submit to or reap from it
(`src/io/aio/ring.cpp:587-602`).  Handles to the slot are thread-local in
libc (astialibc `src/aio/backend_aio.c:98-104`), so one process can hold
several rings at once, one per thread that did I/O, plus a loader ring
(astiadl `ring.h:24-28`).

One submission is one pass over the SQEs under the ring lock
(`src/io/aio/aio.cpp:67-134`).  An operation either finishes inline, parks in
the ring's parked-operation table, or leaves work behind in a device request.
A parked operation is resumed by readiness, a deadline, a signal, or
teardown.

## 2. Data structures

### Ring slot

`ring_slot` (`src/io/aio/ring.hpp:145-176`) is the kernel-side state:

- `owner` - the process that set the ring up (`ring.hpp:148`).
- `waiters` - checked by teardown (`ring.hpp:151`, `ring.cpp:681`); in this
  tree nothing ever increments it, only `clear_slot()` resets it
  (`ring.cpp:362`).
- `park[]` - parked operations, `resource_limits::queue::aio_parked_operations`
  = 64 entries (`ring.hpp:173`; `include/astia/resource_limits.hpp:55`).
- `armed_mask` - parked deadlines (sleep/timeout/poll interval) on this ring
  (`ring.hpp:171`).
- `signal_mask` - parked operations that may be interrupted by a signal
  (`ring.hpp:172`).
- `pending_detached[]` - completion records reserved before an operation body
  runs, so a result is never lost to a full CQ (`ring.hpp:155-162`,
  `ring.hpp:178-211`).
- `notify_pending`, `notify_signaled` - the SIGAIO handshake state
  (`ring.hpp:165-166`).

### Parked operation

`parked_op` (`src/io/aio/ring.hpp:72-134`) carries the flags the wake paths
consult (`readiness`, `sleeping`, `timed`, `poll_timed`, `device_ready`,
`sleep_ready`, `done`, `resuming`, `pending_cqe`) plus the retained
`handle`, the `operation` request, and the park index derived from its
address when it is claimed (`src/io/readiness/aio/poll_add.cpp:26`;
`src/io/aio/dispatch.cpp:445`).

### Waiter index

The waiter index maps `(ring index, park index)` to the file object a
readiness operation waits on (`src/io/aio/ring.cpp:40-58`):

- 32 buckets (`include/astia/resource_limits.hpp:49`), chained with `u16`
  links over `slot_count * parked_slot_count` = 4096 entries
  (`ring.cpp:43-58`).
- Key is the `fs::file*` a `poll_add` waits on
  (`src/io/readiness/aio/poll_add.cpp:58`).
- `snapshot_waiters()` walks one bucket and marks matching (ring, park) pairs
  (`ring.cpp:267-282`).

### Ready list

`ready_list` (`src/io/aio/ready_list.hpp:20-157`) holds weak references to
files with pending work, with a published counter so an idle path never takes
the lock (`ready_list.hpp:24-42`, `ready_list.hpp:44-48`).  Service runs
`file::service_ready()` outside the lock (`ready_list.hpp:70-79`), which
defaults to servicing the file's own pending request queue
(`include/astia/fs/file.hpp:90-93`).

### Shared CQ notify words

`astia_cq_ring` carries `notify_generation` (kernel to user) and `notify_ack`
(user to kernel) (`include/astia/api/aio.h:137-138`).  They are the only
completion wakeup the kernel can deliver to a parked user thread.

## 3. Submission

`io_submit` (`src/io/aio/aio.cpp:67-134`):

1. First runs the deferred scan, before any lock (`aio.cpp:68`).
2. Resolves the ring and validates the cached layout (`aio.cpp:70-88`).
3. Retries completions that could not be posted earlier (`aio.cpp:90`;
   `src/io/aio/dispatch.cpp:557-581`).
4. Consumes published SQEs under the ring lock, one at a time
   (`aio.cpp:92-112`).

`dispatch_one` (`src/io/aio/registry.cpp:37-60`) builds the per-op runner state,
takes its cancellation token, and calls `runner::launch()`
(`src/io/aio/runner.cpp:70-156`).  The handler body runs inline through a
detached task; its continuation re-locks the ring to publish the result
(`runner.cpp:98-144`).

### poll_add

`poll_add::invoke` (`src/io/readiness/aio/poll_add.cpp:9-65`):

1. Resolves the descriptor to an `open_file`; a bad descriptor completes with
   `POLLNVAL` (`poll_add.cpp:13-15`).
2. Samples `ready_generation()` and polls once; ready completes immediately
   (`poll_add.cpp:17-20`).
3. Claims a park slot (`poll_add.cpp:22-24`), or completes `-EBUSY`
   (`src/io/aio/ring.hpp:228-241`).
4. Fills the parked op: `readiness`, `control`, `signal_interruptible`, the
   poll events, the retained handle, and a heap-owned request
   (`poll_add.cpp:28-39`).
5. On OOM it degrades to a completion-only entry (`poll_add.cpp:41-54`).
6. Marks the op signalable and publishes the waiter hint
   (`poll_add.cpp:56-58`).
7. Re-checks the generation: if a device became ready in this window, it
   resumes itself (`poll_add.cpp:60-61`).
8. Returns `pending`; the CQE will come later (`poll_add.cpp:63`).

### sleep

`sleep::invoke` (`src/io/readiness/aio/sleep.cpp:23-92`) validates the SQE
(`sleep.cpp:27-31`), handles the zero/immediate deadline (`sleep.cpp:37-45`),
claims a park slot (`sleep.cpp:47-49`), fills the op, arms the ring bit and
the signal bit (`sleep.cpp:83-85`), and programs the comparator for its
deadline (`sleep.cpp:89`).

## 4. Wake paths

### 4.1 Device readiness marking

A driver that becomes ready calls `io_device_ready_context()` (or the fd /
excluded-user-data variants) (`src/io/aio/aio.cpp:152-206`; wrappers in
`src/sys/aio.cpp:106-116`).  Callers include pipes (`src/ipc/pipe_buffer.cpp:
12-19`), Unix sockets (`src/ipc/unix_socket.cpp:449` and the peer paths),
filesystem I/O (`src/fs/fs_io.cpp:46`, `src/fs/fs_io.cpp:240`) and the fs ready
shim (`src/fs/ready.cpp:9`).

`io_device_ready_context_except` (`src/io/aio/aio.cpp:166-206`):

1. `note_device_ready(dev)` increments the global readiness generation and
   calls the weak `astia_readiness_notify()` hook (`src/io/aio/ring.cpp:
   252-257`), which epoll implements (`src/fs/syscalls/epoll.cpp:197-202`).
2. Snapshots the waiter index for this device (`aio.cpp:172-174`;
   `src/io/aio/ring.cpp:267-282`).
3. For every indexed parked op, under the ring lock, sets
   `op.device_ready = true` when the op is still the poll waiter for that
   device (`aio.cpp:176-200`).
4. Notes the file in the ready list (`aio.cpp:202`; the ready-list helper in
   `aio.cpp:25-35`) and requests a reschedule when in interrupt context
   (`aio.cpp:204-205`).

Note what this path does **not** do: it posts no CQE and does not touch the
CQ notify generation.  Readiness marking only sets a flag; the resume happens
in the deferred scan (4.2).

### 4.2 Deferred scan and resume

`io_process_deferred_ready()` (`src/io/aio/aio.cpp:250-302`) is the scan:

- Reclaims detached ring slots when needed (`aio.cpp:254-255`).
- Services the ready list (`aio.cpp:257`, `aio.cpp:37-42`).
- Returns early when `parked_total` is zero (`aio.cpp:259-260`;
  `src/io/aio/ring.hpp:25-29`).
- For every used ring, under the ring lock, resumes each parked op whose
  `device_ready`, `sleep_ready`, timeout or poll wakeup is set, clearing
  `device_ready` first (`aio.cpp:278-298`).
- Retriggers the CQ notification (`aio.cpp:300`).

It runs from two places: `io_submit` (`aio.cpp:68`) and the scheduler's
context-switch path (`src/proc/scheduler.cpp:527`).

`resume_parked()` (`src/io/aio/dispatch.cpp:595-699`) guards against
double resume and re-post (`dispatch.cpp:604-605`), publishes a queued
completion first (`dispatch.cpp:609-615`), and for readiness ops re-polls the
file: still-not-ready just returns, ready completes the request or posts a
CQE (`dispatch.cpp:623-653`).  Non-readiness ops are only settled here by
cancellation (`dispatch.cpp:655-698`).

### 4.3 CQE post and the SIGAIO protocol

`post_cqe()` writes the CQE and release-stores the CQ tail
(`src/io/aio/ring_layout.hpp:164-181`).  `cq_post()` then calls
`cq_retrigger()` (`src/io/aio/ring.cpp:474-481`).

`cq_retrigger()` (`src/io/aio/ring.cpp:449-472`):

1. Clears `notify_pending` when the user acknowledged the last generation
   (`ring.cpp:455-459`).
2. If nothing is pending, the CQ is non-empty, and the ring has an owner, it
   increments `notify_generation`, records it, sends `SIGAIO` to the owner,
   and wakes signal waiters (`ring.cpp:461-471`).

`SIGAIO`'s default action is ignore (`include/astia/signal.hpp:212-214`), so
the signal only has effect once libc installs a handler.

### 4.4 Userspace park and acknowledge

The libc waiter (`astialibc src/aio/backend_aio.c:460-558`) closes the loop:

1. Installs the handler once, unless the application owns `SIGAIO`
   (`backend_aio.c:413-458`).  A handler inherited from a fork parent is
   recognized by address (`backend_aio.c:429-437`).
2. Acknowledges the current generation by storing
   `notify_ack = notify_generation` (`backend_aio.c:481-490`).
3. Samples the process-wide futex word (`backend_aio.c:492`) and re-checks the
   CQ, so a completion racing this park is never lost (`backend_aio.c:
   494-495`).
4. Parks: `sigtimedwait` on `SIGAIO` when libc owns the handler, with a
   1/2/4 ms backoff timeout (`backend_aio.c:503-537`, `:360`, `:471-475`);
   otherwise a futex wait on the notify word (`backend_aio.c:539-556`).
5. The handler (or the replayed sigtimedwait) bumps the word and futex-wakes
   (`backend_aio.c:375-386`).

The handshake is per ring (`notify_generation`/`notify_ack` live in that
ring's CQ), while the futex word is per process (`g_aio_notify_word`,
`backend_aio.c:375`).

### 4.5 Timer tick

Parked deadlines are tracked per ring in `armed_mask` and globally in
`g_armed_ring_bitmap` (`src/io/aio/ring.hpp:262-303`).  The scheduler tick
calls `io_poll_tick()` (`src/proc/scheduler.cpp:487`), which walks only armed
rings, sets `sleep_ready`/timeout/poll wakeups whose deadline passed, and
re-arms the comparator at the earliest remaining deadline
(`src/io/aio/aio.cpp:345-429`).  Sleep and poll handlers arm the comparator
for their own deadline immediately (`sleep.cpp:89`; `dispatch.cpp:412-452`).

### 4.6 Signal interruption and cancellation

A signal that may interrupt I/O walks the process's rings and completes
signalable control ops with `-EINTR` (`src/proc/process.cpp:1318-1341`;
`src/io/aio/aio.cpp:304-343`; `src/io/aio/dispatch.cpp:454-493`).  Parked ops
advertise themselves through `signal_mask` (`poll_add.cpp:57`;
`ring.hpp:305-321`).

Cancellation goes through the per-op cancellation source attached in
`runner::detached_state` (`src/io/aio/runner.hpp:14-39`); a canceled parked
op is settled in `resume_parked` (`dispatch.cpp:655-698`), and a completion
that races cancellation must not be posted twice (`dispatch.cpp:599-615`).

### 4.7 Teardown

`io_exec_process` (`src/io/aio/aio.cpp:431-476`), `io_exit_process`
(`aio.cpp:478-530`) and the detached reclaim scan (`aio.cpp:208-247`) unmap
the ring and retire the slot.  They are called from exec (`src/proc/
process.cpp:2167`), exit (`process.cpp:1092`) and deferred completion
contexts.  The userspace half is described in section 5.

## 5. Ring ownership, threads, fork and exec

- **Kernel slot**: process-owned, one per `io_setup()`, mapped at
  `ring_base + ring_slot_span * index` (`src/io/aio/ring.cpp:395-431`), with
  exactly one tracked user mapping address (`ring.cpp:427`, `ring.cpp:433-447`).
  `slot_of()` only resolves the owner's address (`ring.cpp:297-317`), so a
  forked child cannot operate on the parent's slot.
- **libc handles**: thread-local `g_ring`, `g_signal_ring` with epochs
  (`astialibc src/aio/backend_aio.c:98-104`); the POSIX AIO slot table caches
  `(ring, epoch)` for cross-thread reaping (`astialibc src/aio/aio.c:13-24`).
  The epoch registry pins a handle for the duration of one use and destroys
  the ring only after its last user (`astialibc src/aio/aio.c:92-160`).
- **fork child**: libc drops the inherited handles and forgets the inherited
  registry without detaching the parent's rings (`backend_aio.c:1979-2010`);
  the loader does the same lazily by comparing the cached owner pid
  (astiadl `ring.h:24-69`).
- **exec/exit**: the kernel is the final owner.  Exec retires the process's
  rings before replacing the image (`src/proc/process.cpp:2167`;
  `aio.cpp:431-476`), and exit reclaims them (`process.cpp:1092`;
  `aio.cpp:478-530`).  libc's `__astia_fio_prepare_exec()`/`_fork()` are the
  optional early release; in the current astialibc tree `fork()` and
  `execve()` do not call them (`astialibc src/process/process.c:211`,
  `src/sys/unistd.c:1213`), so the kernel teardown is the only production
  release.

## 6. Where a wake can be lost

Each row is one hop.  "Observable" is what to look for in a trace or a hung
process.

| # | Hop | What breaks it | Observable |
|---|-----|----------------|------------|
| W1 | Driver calls `io_device_ready_context(dev)` | Driver never signals, or signals a different `fs::file` identity than the polled descriptor's parent | parked poll op with `handle->poll(events) != 0`, `device_ready` false, no waiter-index entry for the device |
| W2 | Waiter hint published vs. device snapshot | `publish_waiter_hint()` races the snapshot; only the generation re-check saves it (`poll_add.cpp:17`, `:60-61`; `ring.cpp:248-257`) | op parked forever after a device became ready in the window; generation changed but op not resumed |
| W3 | Park slot acquisition | All 64 slots in flight -> `-EBUSY` (`ring.hpp:228-241`) | CQE `-EBUSY`; `parked_total` at 64 |
| W4 | Readiness marking -> deferred scan | Marking sets a flag but posts no CQE and sends no SIGAIO (`aio.cpp:198`); only `io_submit` (`aio.cpp:68`) or the scheduler tick (`scheduler.cpp:527`) runs the scan | `op.device_ready == true`, CQ empty, no signal; resumes only on the next tick/submit |
| W5 | Park timeout / comparator | Backoff timeout is the only wakeup when W4 is not serviced; a far-future timer disarms the comparator and stops ticks, so the futex timeout never expires (`astialibc backend_aio.c:471-558`) | parked waiter, no runnable threads, timer comparator at 0/far future |
| W6 | SIGAIO delivered to the wrong thread | SIGAIO is process-directed (`ring.cpp:469`); a thread in `sigtimedwait` only wakes if it receives it, another thread's handler bumps the word instead | notify word increments while the sigtimedwait waiter still times out |
| W7 | `notify_pending`/`notify_ack` | Kernel signals only when the generation was acknowledged (`ring.cpp:455-471`); the ack is written by whichever thread parks, possibly not the ring's consumer | `notify_generation != notify_ack`, CQEs pending, no new SIGAIO |
| W8 | CQ full / pending completion | `post_cqe` fails on a full CQ; result waits in `pending_cqe`/`pending_detached` (`ring_layout.hpp:173-175`; `ring.hpp:178-211`; `dispatch.cpp:557-581`) | CQ full, `pending_cqe` set, completion arrives only after a reap + submit |
| W9 | Deferred CQ table full | `fio_deferred_put` fails -> `-EAGAIN` to the caller (`astialibc backend_aio.c:174-179`) | `-EAGAIN` from `aio_*`/`poll` with CQEs still unread |
| W10 | Teardown vs. cached handle | Ring destroyed/retired while another context holds the alias: stale `cq_off` read (`ring.cpp:659-713`; `aio.cpp:431-530`) | SIGSEGV in `astia_rings_cq`, or `EINVAL` from `aio_error` after the epoch check (astialibc#158) |
| W11 | Signal mask bookkeeping | `signal_mask` bit cleared before delivery, or op not marked `signal_interruptible` (`poll_add.cpp:57`; `ring.hpp:305-321`; `aio.cpp:327-338`) | process stays parked with a pending, unblocked signal |
| W12 | Cancel vs. completion | Completion posted after cancel, or pending record republished after `done` (`dispatch.cpp:509-532`, `:599-615`) | two CQEs with the same `user_data`, or none |

Notes on individual rows:

- **W1** is the only hop owned by every driver: the marking loop matches on
  `op.handle->parent().get() == dev` (`aio.cpp:196`), so a readiness notified
  through a different file object is invisible.  The waiter index is keyed by
  the same pointer (`poll_add.cpp:58`).
- **W4/W5** are the design's documented weak point: readiness is serviced by
  the scan, and the scan runs on ticks and submits.  A ring waiter blocked in
  the park is relying on either another thread ticking or its own timeout to
  enter the scan again.
- **W6/W7** only matter when a ring is used by more than one thread, or when
  a handle is inherited across fork.  The notify words are per ring, the
  futex word is per process, and the signal is per process.

## 7. Open issues on this map

### astiakrn#951 - MIPS intermittent sshd-session NULL load

The issue reports an intermittent userspace TLB Load fault in `sshd-session`
with `badvaddr=0`, 2 pass / 1 fail in the SSH smoke, plus one hang during
banner exchange, and notes that a user NULL load should terminate the process
with a signal instead of reaching the kernel's DEBUG_EXIT path.  The AIO
poll-stall shape (a soak that stalls 4/18) comes from the MIPS soak, not from
the fault itself, so the mapping is:

- Most plausible hops: **W4-W7** (readiness serviced only on tick/submit, park
  timeout as the only fallback, SIGAIO delivered to another thread, ack owned
  by the wrong ring consumer).
- **W10** is ruled out for the kernel side by the ring-ownership checks
  (`ring.cpp:297-317`), but a libc-side inherited handle was exactly the
  astialibc#144 shape.
- The NULL load itself is not explained by the table: it says a userspace
  pointer was zero, which is one step further than a lost wake.  Treat the
  AIO mapping as a hypothesis until the faulting instruction is resolved
  against `sshd-session`'s symbols.

### astialibc#144 - forked AIO wait consumes a different TLS ring

The issue traces a `poll_add` submitted by tid 5 on ring A while tid 6 waits
on ring B, with the kernel posting the completion to a third slot.  It sits
at the intersection of:

- **the per-thread ring model** (section 5): the completion lands on the
  submitting thread's ring, but the waiting thread parks on its own TLS ring;
- **W7**: `notify_generation`/`notify_ack` belong to the ring that got the
  CQE, and the acking thread may be another ring's consumer;
- **W10**: after fork, an inherited handle can name the parent's ring until
  the child detaches it (`backend_aio.c:1979-2010`; astiadl `ring.h:45-69`).

### Destroy-then-use (astialibc#158, merged)

The ring slot could be destroyed while the POSIX AIO slot table still cached
its handle, and the next `aio_error()` read `cq_off` from the unmapped
header.  That is **W10**.  The fix tracks handles with an epoch, pins them for
one use, and completes a stale carrier with `EINVAL` instead of dereferencing
it (`astialibc src/aio/aio.c:92-160`).

## 8. Observing a lost wake

- `parked_total` (`ring.hpp:25-29`): nonzero means parked work exists.
- `armed_ring_bitmap` (`ring.hpp:262-303`): which rings have deadlines.
- `slot.park[i]` flags (`ring.hpp:72-134`): `device_ready`, `sleep_ready`,
  `pending_cqe`, `done`, `resuming` tell which hop stalled.
- Waiter index (`ring.cpp:207-282`): whether the polled op is reachable from
  the device that became ready.
- CQ cursors and notify words (`api/aio.h:128-139`): `tail != head` with
  `notify_generation == notify_ack` means nobody armed the notification;
  `notify_generation != notify_ack` with no waiter progress means the ack is
  stuck on another thread.
- The libc park (`backend_aio.c:471-558`): the backoff shift and whether the
  process owns SIGAIO say which branch a waiter is in.
