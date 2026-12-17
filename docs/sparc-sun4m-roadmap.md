# SPARC sun4m roadmap: from early boot to launching init

The early-boot stage is a stepping stone. The goal for the SPARC port is the
generic kernel graph reaching `kmain_entry` and spawning `/init`, the same
target the other ports pursue.

## Milestones

### M1 - early boot stage (done, merged)

Romvec handoff parse, trap table with register-window spill/fill, SRMMU
identity map, Slavio interrupt routing, five-tick timer IRQ proof, software
trap return and MMU fault probe. Verified by
`scripts/run-sparc-sun4m-smoke.sh`.

### M2 - generic graph links for SPARC (next PR)

Compose the generic kernel sources for `ARCH=sparc` behind
`ASTIA_SPARC_GENERIC`, mirroring the AArch64 `ASTIA_AARCH64_GENERIC` block, and
fill the architecture contract until the image links and reaches
`kmain_entry`:

- `page_map` over the SRMMU: runtime map/unmap/protect with `page_flags`,
  per-address-space context allocation, page/context/whole TLB flushes.
- `context`: kernel thread switch and fresh-context bootstrap.
- `cpu`: interrupt gate, interrupt enter/exit nesting, reschedule bookkeeping,
  online CPU index.
- `interrupts`: interrupt table wiring, `interrupt_frame` overlay, user fault
  hook.
- `timer`: Slavio system timer through the shared timer policy
  (`timer_ticks`/`hz`/`ns`, next-event arming, tick hook).
- `tls`: thread pointer in `%g7`.
- `platform`: debug exit (ESCC + Slavio power-down), reset.
- `pci_config`: no PCI on sun4m - stub with the documented error.
- `entropy`: timer-jitter seed until a real source exists.
- Overlays under `include/arch/sparc/astia/arch/`: `exception_frame.hpp`,
  `interrupt_frame.hpp`, `signal_context.h`, `syscall_image.hpp`,
  `raw_syscall.h`.
- `user_layout.hpp` chain: a SPARC 32-bit user address-space policy.

Exit criterion: a SPARC generic build links and `kmain_entry` runs the init
plan until it reports its first real failure, with serial output through the
ESCC.

### M3 - kmain reaches the scheduler and spawns /init

- Heap and page allocator from the handoff memory ranges.
- Initrd discovery on sun4m: QEMU loads `-initrd` at `INITRD_LOAD_ADDR`
  (`0x800000`), the firmware hands the range over through fw_cfg; the SPARC
  boot layer must translate it into `boot_info.initrd`.
- ELF exec of `/init` from the initrd and the first scheduler switch.
- Known first-failure candidates (from MIPS): heap growth, page-map
  permissions, interrupt routing.

### M4 - /init runs (ILP32 userspace)

- User mode entry and return: `PSR.S = 0`, user register windows, WIM across
  the user/kernel boundary, `ta` syscall vector.
- FPU context: microSPARC-II has a separate FPU register file; user threads
  need save/restore.
- Signal context, syscall image, TLS.
- VIVT cache maintenance on address-space switches and page-map changes.
- Userspace build for SPARC ILP32: libc + init from the outer submodules.

## Contract inventory for M2

The generic graph includes these `include/astia/arch/` headers, so the SPARC
port must provide their out-of-line definitions:

| Area | SPARC must provide |
| --- | --- |
| `context.hpp` | opaque context, kernel/user context create/prepare/fork/destroy, `context_switch`, resume flags, FS-base hook |
| `cpu.hpp` | halt, interrupt gate control, fences, kernel stack, interrupt depth, reschedule state, CPU online publication, current index |
| `interrupts.hpp` | `interrupt_frame` operations, `init_interrupts`, IRQ handler/callback registration and masking, GSI routing, vector registration, MSI lookup |
| `page_map.hpp` | page-map create/move/destroy, 4 KiB map, unmap/protect, translation/access, activation, TLB invalidation, `kernel_page_map` |
| `timer.hpp` | tick count/frequency, monotonic time, deadline arming, timer source, hook registration |
| `tls.hpp` | `tls_thread_pointer_offset` matching the executable's TLS variant |
| `user_layout.hpp` | `user_layout_policy` for the 32-bit SPARC user address space |
| `mmio.hpp`, `io.hpp`, `pci_config.hpp` | MMIO window/reservation, PIO access, PCI config (sun4m has no PCI: documented stub) |
| `platform.hpp` | `machine_name`, `init_scheduler`, online CPU count, `debug_exit` |
| `signal.hpp`, `entropy.hpp`, `hpet.hpp`, `layout.hpp` | signal-context capture/validate, entropy sources, HPET (absent), kernel layout constants |

Overlay headers under `include/arch/sparc/astia/arch/`:
`exception_frame.hpp`, `interrupt_frame.hpp`, `raw_syscall.h`, `signal_context.h`,
`syscall_image.hpp`.

Dependency: the ELF loader currently assumes ELF64 little-endian and knows only
AArch64/x86-64 machines. The ELF32 class-dispatch loader is owned by the MIPS
port; SPARC consumes it instead of forking it.

## Register-window budget (measured)

At a trap on window T with an interrupted call chain of depth d, the free
window budget is exactly `d + 1` saves: the single invalid WIM window sits at
`T - (d + 1)`. There is no way to widen it by moving WIM: windows beyond the
invalid one are live callers, and windows before it are only reachable by
spilling the live ones.

Consequences:

- Spill/fill service is no longer the depth limit: with the ring protocol
  below, the C dispatcher can run an arbitrary call chain inside the trap
  (measured: 30/30 boots to the first ring-3 syscall, repeated five times,
  raw and zstd initrd).
- A scheduler or console path inside the IRQ handler still has to respect
  the window protocol; deferred-interrupt handling remains the design for
  the scheduler itself.
- GNU `-mflat` would remove the window pressure but is GCC-only, changes the
  ABI and is not the port's path (scratch experiment only).

## Arch-contract gaps specific to SPARC

- Register windows in the generic trap path: the current stage proves the
  mechanism, but the generic graph needs user windows plus deeper kernel
  chains; QEMU refuses nested window-overflow traps with `PSR.ET = 0`, so the
  trap entry must budget windows explicitly.
- SRMMU address-space contexts and TLB shootdown (single CPU first).
- VIVT caches on microSPARC-II: page-map changes and context switches need
  cache flushes before user mappings are real.
- Big-endian 32-bit ABI: syscall image field layout, `usz` = 32 bits, no
  `__int128`.
- SMP on sun4m (multiple CPUs) is out of scope until init runs on the boot
  CPU.

## M4 design: user entry and syscall path

Frozen ABI (with the userspace lane): `%g7` thread pointer, variant I, offset
16; syscall `%g1` number, `%o0`-`%o5` arguments, `ta 0x10` (trap type `0x90`),
`%o0` result as Astia negative errno; static init image at `0x40000000`;
first userspace marker `init: userspace entry pid=<n>` on stderr.

Entry: `context_prepare_user_start` builds a user window image (PC/nPC,
PSR with S=0, ET=1, PIL=0, CWP at a user window, EF for the FPU, `%g7`, user
stack) and the switch trampoline executes the V8 return sequence
(`jmp %l1; rett %l2`) after the PSR write delay. WIM must reserve the user
windows before the first user save.

Syscall trap: `ta 0x10` enters the trap window whose `%i` registers are the
user's `%o` arguments and whose `%l` registers are the user's locals. The
entry must save the whole user window into the syscall image, switch to a
kernel window/stack, dispatch, write the result image, and return with the
user window intact. This is the same user-window spill problem as the IRQ
path; it is the next implementation.

## Current M4 state (branch sparc-init)

Working: /sbin/init is loaded from the initrd, a user context is created, the
first user instruction executes, and the first TA syscall (getpid) is served.
The trap dispatcher runs with synchronous traps enabled at PIL 15 so the
normal WIM spill/fill service the C call chain, and it has a dedicated
per-nesting trap stack (3 x 64 KiB) with a 128-byte frame per level, addressed
from `.bss` at return rather than through a window register.

The register-window ring is now consistent across a trap taken in any ring
state (verified):

- A trap can be taken while its trap window is the invalid window (the
  interrupted code was one SAVE from a window overflow).  The common entry
  now spills the window below it and rotates WIM right, exactly the Linux
  `etrap` normalization, so the trap window is valid before the C dispatch.
- RETT checks the window it will enter (CWP+1) against WIM.  The return path
  now refills that window first (rotate WIM left, enter it, reload it from
  its spill area) instead of letting RETT take a window-underflow trap that
  the underflow handler would misinterpret as a RESTORE.
- The common entry no longer writes back a stale WIM after the dispatch:
  the spill/fill handlers legitimately rotate WIM while the C chain runs,
  and restoring the trap-time value discarded that state (this was the
  dominant failure signature).
- A physically accurate ring model (`SAVE`/`RESTORE`/trap entry/RETT with
  %o of one window aliasing %i of the next) reproduces the old corruption
  deterministically and passes 102 trap-position/depth scenarios with the
  protocol above.

Measured: 150 consecutive boots (5 x 30, raw and zstd initrd) reach
`core: init launched pid=1` and the first ring-3 syscall
(`USER SYSCALL nr=0xa`) with zero failures; the stage smoke test stays green.
Before the fix the same loop failed about 1 boot in 3 (21/30).

The next edge case was a spill slot that does not exist yet.  Inside a
ring-3 fault the kernel runs a deep C chain, and that chain wraps past the
invalid window and spills live user windows at their `%sp` - normally the
user stack.  A lazily grown stack can have no page under the current `%sp`
at that moment: the very first touch of that page is the fault being
dispatched.  The overflow handler runs with traps disabled, so the store
became a data access error in Error state (`pc` in `wof_entry`, `%sp` on the
user stack, `psr.PS = 1`).  `process::build_user_stack` now backs the whole
stack VMA before the thread runs: on this port the stack is the window spill
area, so it must be resident rather than demand-paged.  The VMA is the
RLIMIT_STACK reservation (256 KiB by default), so the cost is bounded.
Verified: 20/20 boots with the V8-clean initrd reach
`init: userspace entry pid=1` and then exit cleanly (the initrd has no
daemons, so init exits 1 into the deliberate `init terminated` panic),
20/20 with the marker initrd, stage smoke green.

Open issues, in order:

1. The trap entry stores its frame in the shared kernel half today only by
   accident of the trap stack being in the kernel image; per-process address
   spaces still need kernel stacks in the shared kernel half (the part
   `page_map::create(parent)` clones), so any user trap entry can store its
   frame.  Shared with MIPS and AArch64 address-space work - no SPARC
   workaround.
2. Syscall return to user: wired for the ordinary, signal and sigreturn
   paths.  A ring-3 TA saves the user `%o0-%o7`, `%o6`, PC/PSR and the
   callee-saved window (CWP+1) into the trap frame, calls
   `astia_syscall_dispatch` when the generic graph is linked, writes the
   result into the user `%o0`, and RETTs to ring 3 (the bring-up image
   without the machinery keeps the proof behaviour).  `/init`'s getpid TA
   returns 1 and the user resumes after the `ta`.  The return path installs
   the image's callee-saved window and resumes at the dispatcher's final
   position (execve's `set_resume_point` is no longer advanced twice).
   Remaining: a reschedule boundary for blocking syscalls.
3. The ELF loader needs the full SPARC relocation set once init is linked
   with REL relocations; the shared relocation-test design from the RISC-V
   port should include the WDISP30 opcode-preservation regression and the
   RELA/REL contrast.
4. Routing ring-3 faults to the process/signal layer is wired: the trap
   dispatcher offers a ring-3 synchronous fault to the registered repair and
   signal hooks, and a queued kill is consumed at the deferred boundary in
   trap.S (`astia_sparc_pending_exit`) after the dispatcher returns.  The
   earlier `resume_pending` fault (`ld [%i0 + 0x9c]` with `%i0 = 1`) was not a
   fault-routing bug: `context_switch` saved and restored only the window it
   ran in and never restored `WIM`, so the resumed thread's caller windows
   still held the exiting thread's trap-path registers.  `%i6` was the
   abandoned trap's stack pointer instead of the wait frame pointer, and
   `[%fp - 20]` read a thread object's `_state` field (`1`) as the `shptr`
   control, so `resume_pending` received `%i0 = 1`.  context.S now captures
   and restores all eight windows plus `WIM` (see
   docs/sparc-v8-window-protocol.md section 5).  Verified: the illegal
   instruction in the current init is delivered as SIGSEGV and init exits
   with status 11 into the deliberate `init terminated` panic, 30/30 boots,
   no `EXCEPTION` report.  Remaining: the trap-stack depth counter is not
   part of the thread context, so a thread abandoned in a trap keeps its
   slice and two threads suspended in traps share slices (deferred, see the
   review-fix notes below).
5. The spill handler still trusts `%sp`.  Backing the stack VMA closes the
   lazy-growth case, and the fill paths now range-check the address against
   the user policy before reading supervisor memory into the user window.
   The spill side cannot be classified the same way (a trap from ring 3 may
   legitimately spill a window whose `%sp` is a kernel stack), and an
   in-range but unmapped `%sp` still faults with traps disabled.  A
   kernel-owned spill area for user windows (pcb-style) is the real fix;
   it needs incarnation tracking, because a naive per-window slot loses
   contents when a window is spilled twice between fills.

### Review fixes (branch sparc-review-fixes)

Fixed: window register images are stored before WIM is rotated; the trap
table is exactly 256 entries; trap nesting is bounded with a defined
report; faults are classified by trap type before SFSR/SFAR is read; the
timer converts ticks at the programmed interval; page_map destruction
releases its root and SRMMU context; signal entry/restore carries the full
user window through a valid pre-RETT PSR (S=1, PS=0, ET=0, PIL=0), the
fault context covers `%o0-%o7`, `%o6` and the callee-saved window,
validation accepts exactly that shape, and non-ordinary returns resume
instead of powering down with no double TA advance; the fresh-context path
orders its PSR/%o6 writes and derives CWP from the live WIM.

Deferred, in order of need:

- Kernel-owned spill area with incarnation tracking.  The handler needs a
  per-thread stack of saved window images (`depth[8]` plus images), because
  a window can be spilled again before its fill when trap levels nest; the
  area must travel with the thread context, and `context_switch` would
  have to migrate the boot thread's working state into the first switched
  context.  This is also the clean fix for the spill-side `%sp` trust and
  for refilling an unmapped user stack.
- Per-thread trap state.  `trap_nest_depth`, the frame array and the trap C
  stacks are globals; a thread switched out inside a trap keeps a slice and
  a resumed thread can recover the wrong frame.  The fix is a per-thread
  trap stack (or slice ownership recorded in `context` and restored by
  `context_switch`) plus a depth field in `context`; it is a precondition
  for blocking syscalls and belongs with the context layout work above.
- Fault-safe refill of an in-range but unmapped user `%sp`.  Needs either
  the kernel-owned spill area or an exception-table style recovery around
  the refill loads; the range check cannot prove the page is mapped.

### Second review round (branch sparc-review-fixes-2)

Status: no fix from the second review round is verified yet, so this branch
carries no functional change.  The remaining findings are the five blockers
(kernel spill area, in-trap exit depth, fault-delivered handler window,
timer source, fill-side checks) plus the signal-ABI supplement (fault-window
install, stale callee snapshot, sigreturn TA re-execution, context lower
bound, restored PIL, FPU enable, `%y`/nPC/restorer).

What was learned while attempting them:

- The kernel-owned spill area with incarnation tracking was prototyped as a
  per-thread LIFO in `context` (spill pushes the 16 registers of one window,
  fill pops; depth is the incarnation counter), with `start.S` seeding the
  boot stack from the ring flush and `context_switch` carrying the state.
  It cannot land before a separate problem is understood: a context of that
  size reproducibly hangs the boot at `init: proc`.  Verified on the
  unmodified branch by adding 32 KiB of padding to the 600-byte context -
  two of two boots hang - while the 600-byte context boots; the same
  sensitivity explains the range of intermittent hangs seen with larger
  contexts.  A smaller spill area is not a workaround, since the needed
  depth is set by the call chain.
- A per-thread trap state that removes the shared three-slice trap stack
  (trap C dispatch on the thread's own kernel stack, depth in `context`) was
  also prototyped.  With a periodic timer, threads suspended inside traps
  can still exhaust a shared slice pool; the kernel-stack shape has no
  shared pool.  It is unverified for the same context-size reason.
- With the periodic timer running, timer traps arrive while kernel code is
  already inside a trap dispatch, so nested trap levels are real even when
  generic code does not deliberately unmask interrupts.

## Coordination

- 32-bit group: user VA layout policy, TLS variant/offset, syscall image
  struct layout, FPU state, page size, and the `wide_bytes_t` fallback.
- arm7l owns the shared `common.hpp` architecture case chain.
- `timer_source` v4 (astiakrn#380) is in main: the Slavio timer adopts it
  with the normalized 22-bit counter and the timer base in its context.

### 32-bit group check-in

Converging on a shared *shape* with per-arch values and packing:

- ARMv7 (arm7l): image 0x00010000, mmap 0x10000000, stack 0x20000000,
  TLS/ring up to 0x38000000; TPIDRURW, variant I, offset TBD; 20-word
  syscall image (banked sp/lr under RFEIA); soft-float; traps: 16-byte heap
  header alignment, ABI struct-size asserts, libgcc helpers.
- MIPS (O32): USEG [0, 0x7fffffff] (KSEG0 kernel map is outside), stack near
  0x7fff0000; CP0 UserLocal via rdhwr $29, variant I, offset 16; per-arch
  O32 image open to sharing; soft-float.
- i686: image 0x08048000, 3G/1G split, mmap 0xB7FFF000, stack 0xBFFFF000;
  %gs, variant II, offset 0; 16-word image; lazy FPU; traps: bare-metal
  libc++ thread API, long double under -mgeneral-regs-only, LP64 asserts in
  astia/api/aio.h, tautological u64/usz compares, freestanding <string.h>.
- riscv32: bring-up only; plans tp, variant I, ecall a7; soft-float.

SPARC notes: %g7 thread pointer, variant I; microSPARC-II has a real FPU so
FP context is needed (eager first); the kernel identity map stays resident,
so the user window must avoid [0, 128 MiB) and [0x70000000, 0x72000000).
TLS offsets are a libc decision settled together at M4.
