# SPARC V8 register-window spill/fill protocol

Reference note for window overflow (spill) and underflow (fill). Window
arithmetic is modulo `NWINDOWS`; `h` is the window with the set bit in WIM.

## 1. Architectural semantics

- `CWP` is `PSR[4:0]`: SAVE tries `CWP-1`, RESTORE/RETT try `CWP+1`
  (V8 §4.2 p. 29, §7.5 p. 77). A set `WIM[new_CWP]` raises
  `window_overflow` (tt=0x05) or `window_underflow` (tt=0x06) (V8 Table 7-1
  p. 76; SAVE/RESTORE pp. 117-118; RETT B.26 p. 127).
- The faulting instruction is aborted. The manual: `new_CWP` is written into
  CWP only if the WIM bit is 0, and SAVE/RESTORE behave as ADD only when no
  trap is generated (pp. 117-118). CWP is not committed, the ADD is not done.
  QEMU models this: `HELPER(save)`/`HELPER(restore)` raise
  `TT_WIN_OVF`/`TT_WIN_UNF` before `cpu_set_cwp()`
  (`target/sparc/win_helper.c`).
- Trap entry (V8 §7.5 p. 77): `ET <- 0`; `PS <- S`; `S <- 1`;
  `CWP <- (CWP-1) mod NWINDOWS` *without a WIM test*; `r[17] <- PC` and
  `r[18] <- nPC` in the new window (`%l1`, `%l2`); `PC <- TBR`;
  `nPC <- TBR+4`. PSR.PS keeps the previous mode, PSR.S becomes 1. QEMU
  `sparc_cpu_do_interrupt()` matches, including `regwptr[9]=pc` and
  `regwptr[10]=npc` (`int32_helper.c`).
- Hence the trap window is `CWP-1` of the trapped context: for an overflow
  exactly the invalid window the SAVE wanted; for an underflow two windows
  below the invalid one.
- `%l1/%l2` are the only copy of the trapped PC/nPC. RETT increments CWP
  (checking WIM again), restores `S <- PS`, sets `ET <- 1`, and performs a
  delayed transfer (V8 B.26). The canonical return `jmp %l1 ; rett %l2`
  re-executes the trapped instruction as RETT's delay slot (DCTI couple,
  Table 5-12), so the ADD happens exactly once, after the window has been
  freed or loaded. V8 p. 118: the handler "returns to the trapped
  instruction to reexecute it."
- If ET=0 when a precise trap occurs, the processor halts in error_mode
  (V8 §7.5 p. 77; QEMU aborts likewise): never hit WIM with ET=0.

## 2. Canonical spill/fill handlers
Invariant: if `WIM[h]=1`, the 16 words of window `h` (`%l0-%l7`, `%i0-%i7`)
are already in memory at `[%sp of window h]`, or `h`'s frame is dead. WIM is
the boundary pointer between the register-file cache and the memory-resident
part of the call chain.

**Overflow.** Before: `CWP=c`, `h=c-1`, WIM={h}.
1. SAVE to `h` traps; CWP stays `c`.
2. Trap entry: `CWP=h`; `%l1/%l2` = PC/nPC. V8 p. 28 (Figure 4-2): with
   CWP=0 and WIM[7]=1, "the overflow trap handler uses the w7 locals".
3. Compute `WIM' = ROTR(WIM,1)` = {h-1}.
4. `save` -> `CWP=h-1`; store l0-l7/i0-i7 at `[%sp]`. Write `WIM'` (with the
   required nops) so no window trap occurs while ET=0: Linux `wof.S` writes
   it after the `save`; the minimal example clears WIM first.
5. `restore` -> `CWP=h`; `jmp %l1 ; rett %l2`: RETT moves CWP to `c`, the
   delay-slot SAVE moves it to `h` and does the ADD; resume at PC+4.

After: `CWP=h`, WIM={h-1}. The handler *established* the invariant: the
window marked invalid is the one just spilled. WIM moved one step in the
SAVE direction (rotate right).

**Underflow.** Before: `CWP=c`, `h=c+1`, WIM={h}.
1. RESTORE to `h` traps; CWP stays `c`.
2. Trap entry: `CWP=h-2`.
3. Compute `WIM' = ROTL(WIM,1)` = {h+1}.
4. `restore` (to h-1), `restore` (to h); load l0-l7/i0-i7 from `[%sp]`,
   valid only by the invariant.
5. `save` (to h-1), `save` (to h-2). Write `WIM'` with nops (Linux early,
   NetBSD in h+1, the minimal example after clearing WIM).
6. `jmp %l1 ; rett %l2`: RETT moves CWP to h-1, the delay-slot RESTORE
   moves it to h and does the ADD; resume at PC+4.

After: `CWP=h`, WIM={h+1}. The handler *consumed* the invariant for `h` and
moved WIM one step in the RESTORE direction (rotate left). It does not spill
h+1; it assumes h+1 was spilled earlier and not re-entered since. Overflow
pushes h-1, underflow pops h and marks h+1, so WIM retraces the spill order
(LIFO). This holds for a well-formed call chain but breaks when a window is
used unaccounted for (user RETT/RESTORE walking, handlers in ring windows);
V8 p. 191 reserves the next SAVE-direction window for trap handlers.

## 3. The trap window
- Overflow: trap entry lands in the invalid window. Safe only because its
  frame is in memory (the invariant); `%l1/%l2` are already clobbered.
- Underflow: trap entry lands in `h-2`, a valid window; the handler later
  deliberately enters `h`.
- Trap entry never checks WIM, so a handler cannot assume the trap window is
  valid or that a nested trap will not decrement into it.

Running substantial C in the trap window additionally requires:

- Saving PSR/PC/nPC to a memory trap frame before enabling traps: a nested
  trap overwrites `%l1/%l2`.
- Setting `%sp` to a kernel stack: trap entry leaves the trapped context's
  sp (possibly user), and only 64 bytes at `[%sp]` are guaranteed (V8 p. 189).
- Making window state safe before any C prologue: a `save` in C with ET=0
  and WIM set halts the machine. Clear/rotate WIM so the next window is
  valid, dedicate a window, or clean the trap window and set WIM explicitly.
- Not letting C run in a ring window that can be spilled: once ET=1 an
  overflow can spill the trap frame; copy it out or exclude the window.

## 4. Design patterns
- Single invalid window + minimal asm spill/fill (classic): fastest and
  smallest; needs careful invariant management and user-stack validation.
- Static per-window save areas (per-process `pcb` buffer or fixed array): no
  trust in user `%sp` when the user stack is bad (NetBSD `pcb` rw[], Linux
  `TI_REG_WINDOW`); costs memory and a slower path.
- Dedicate a window to trap handlers (keep it valid, keep WIM elsewhere):
  trap entry and nested traps never collide with the hole; one window less
  for user code (V8 p. 191).
- Trap stub that does not run C in the ring window: save the frame, switch
  stack, leave the ring window, then enable traps and call C; robust, costs
  a few instructions per trap (NetBSD `clean_trap_window`).
- Flush windows at context switch or before walking (`FLUSHW`): simple and
  correct; expensive, and collapses the file to the minimum valid windows.
- Multi-bit WIM / separate user-window masks: keeps user windows in the
  file across kernel entry; most complex to reason about (Linux `uwinmask`).

## 5. Context switches
A context switch cannot carry only the window it runs in: the ring is a
CPU-wide resource, so once another thread (or a trap handler on top of it)
has run, every caller window of the suspended thread holds someone else's
registers, and `WIM` describes someone else's spill boundary.  The generic
kernel's `context_switch` (`src/arch/sparc/context.S`) therefore captures
all eight windows of the outgoing ring (`%l0-%l7`, `%i0-%i7` per window)
plus `WIM`, and restores them for the incoming thread.  `CWP` is rotated
with `WRPSR`, which does not consult `WIM`, and the loops keep all state in
`%g` registers because the `%l/%i` names follow the rotation.  Since
`%o6` of window `w` is `%i6` of window `w-1`, the per-window stack pointer
is part of the saved image.  Freshly prepared contexts (first kernel entry,
first user entry) have no captured ring and keep the single-window path.
The counter of nested trap levels and the trap stack top are now part of the
context: context.S carries them across a switch, and each heap context owns
its trap stack, so a thread abandoned inside a trap keeps its levels to
itself and they die with it.
The spill LIFO above is part of the context, so a switched-out ring keeps
its memory-resident windows.

Forking a user thread needs the ring as it was at trap entry, not as it is
when the fork syscall runs: the dispatch has overwritten windows and pushed
images since.  The ring is not reconstructible from the LIFO alone (a SAVE
into a valid window overwrites it without a push), so a ring-3 software trap
records a snapshot next to its frame before entering C: all eight windows,
WIM and the per-window LIFO depths.  `context_prepare_fork` copies that
snapshot into the child, rewinds the child's LIFO copy to the recorded depths
(the dispatch only pushed above them, so the images below are untouched) and
points the child at a synthesized copy of the TA frame with `%o0 = 0` (the
fork result).  The child then replays the parent's ring-3 return path and
continues the parent's user call chain.  A suspended trap chain is always
anchored at the full trap stack top: a resume restores the depth for the
nesting bookkeeping but must not shift the frames by it.

Port note (M4): the classic spill area of window `w` is `[%sp(w)]`, so for
a user ring the memory-resident part of the chain would live on the user
stack - a store to a ring-3-chosen address on spill and a supervisor read
from it on fill.  The sun4m port therefore stores every image in a
kernel-owned LIFO instead: `context` carries one `spill_slot` per window
(depth at +0, images at +0x40, 127 incarnations each), `active_spill_state`
names the running one, and the spill handler, the underflow handler, the
trap-entry normalization and the pre-RETT refill all push/pop it.  The
depth is the incarnation counter, so a window spilled twice between fills
keeps both images (a single slot per window would lose the older one).
`context_switch` carries the LIFO with the ring: the boot scratch is
migrated into the first switched-out context, a context that restores a
captured ring activates its own spill area, and a freshly prepared context
keeps the live ring's state.  Fills never read user memory, so a lazy or
unmapped user stack is no longer a window-handler hazard.

A slot that overflows or underflows is a ring violation, not a machine
fault: the push is dropped or the window is handed back zeroed (never stale
register data), and the handler resets the ring - empty spill state, one
invalid window below the trap window - and returns the process to PC 0 when
the violation came from ring 3.  That address is unmapped in user mode, so
the ordinary fault path delivers SIGSEGV and kills the thread; a user
program can neither power the machine off nor read kernel register images
out of the file.

Port note (M4): the spill area of window `w` is `[%sp(w)]`, so for a user
ring the memory-resident part of the chain lives on the user stack.  A trap
can arrive with the page under a live `%sp` not mapped yet - the first touch
of a lazily grown stack is exactly such a fault - and the overflow handler
runs with traps disabled, so the spill cannot take a page fault.  The port
therefore backs the whole stack VMA before a user thread runs (see
`docs/sparc-sun4m-roadmap.md`, M4 state): the stack is the spill area, so
it must be resident.  A spill whose `%sp` is outside the VMA is still
fatal.

## Sources

- SPARC V8 manual: https://courses.grainger.illinois.edu/cs423/sp2011/lectures/sim_public/sparcv8.pdf
- Window/stack notes: https://cseweb.ucsd.edu/~gbournou/CSE131/sparcstack.html
- QEMU: https://github.com/qemu/qemu/blob/master/target/sparc/win_helper.c and /target/sparc/int32_helper.c
- Linux: https://github.com/torvalds/linux/blob/master/arch/sparc/kernel/wof.S and /arch/sparc/kernel/wuf.S
- NetBSD: https://github.com/NetBSD/src/blob/trunk/sys/arch/sparc/sparc/locore.s
