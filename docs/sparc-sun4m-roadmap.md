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

## Coordination

- 32-bit group: user VA layout policy, TLS variant/offset, syscall image
  struct layout, FPU state, page size, and the `wide_bytes_t` fallback.
- arm7l owns the shared `common.hpp` architecture case chain.
