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

- The current C dispatcher is bounded to two SAVEs (interrupt acknowledge and
  tick accounting); a depth canary (marker in `%l0` across recursion) passes
  but the ring is not left consistent afterwards, so the spill/fill pair
  needs a rework before it can be trusted under a full rotation.
- A scheduler or console path inside the IRQ handler exceeds the budget.
  Two designs are on the table: a correct full spill/flush of the live
  windows around the handler, or a deferred-interrupt model where the handler
  only acknowledges and marks work, and the scheduler runs at safe points
  outside the trap.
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
first user instruction executes, and the first TA syscall (getpid) is served
and returns to user. The trap dispatcher runs with synchronous traps enabled
at PIL 15 so the normal WIM spill/fill service the C call chain, and it has a
64 KiB stack.

Open issues, in order:

1. The trap entry stores its frame on the kernel stack from a user trap, and
   the active process address space faults on that kernel `.bss` page.  The
   fix the other ports converged on: kernel stacks must live in the shared
   kernel half of every address space (the part `page_map::create(parent)`
   clones), not in a per-process page, so any user trap entry can store its
   frame.  Shared with MIPS and AArch64 address-space work - no SPARC
   workaround.
2. The return state must be reconstructed from a static frame right before
   RETT after re-adopting the ring, with the user PSR (S=1, PS=0) written
   back; do not reserve the trap window in WIM.
3. The unaligned trap during initrd processing decodes to `ld [%fp - 16]`
   in `initrd_mount::attach` with an odd, PSR-like `%fp`: a window restore of
   the wrong window's data.  QEMU's `-d int` log of a failing boot shows the
   corrupting sequence, and upstream `win_helper.c`/`int32_helper.c` confirm
   the semantics:
   - `SAVE`/`RESTORE` raise window overflow/underflow *without* committing
     `CWP`, and trap entry unconditionally does `CWP <- CWP - 1` - a trap can
     run in the invalid window while that window's spill area is stale.
   - Captured: an external interrupt taken with the trap window invalid
     (`CWP=2`, `WIM=0x02`); on the dispatcher epilogue a `RESTORE` into that
     window underflows and refills it from stale memory.  In one capture the
     spill area *was* the trap frame, because `trap_common` set `%sp = %l5`,
     so spilling a window overwrote the saved `%l5`/PSR/PC/nPC; the return
     path then wrote a zero PSR and `RETT` took a Privileged Instruction trap
     with `ET=0` ("Error state").
   - Two fixes were prototyped and rejected as unproven: `%sp` 64 bytes below
     the trap frame, and rotating WIM at trap entry when the trap window is
     invalid.  Each removed one signature, but the boot stayed flaky
     (2/20 failures vs 4/30 baseline - not significant), so the ring handling
     needs a more complete design before M4 is claimed.
4. The ELF loader needs the full SPARC relocation set once init is linked
   with REL relocations; the shared relocation-test design from the RISC-V
   port should include the WDISP30 opcode-preservation regression and the
   RELA/REL contrast.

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
