# MIPS64 userspace-init handoff

State: `mips64-port` kernel `bd0fad87` (after the superseded checkpoint
`7e303543`). The bring-up smoke passes and the generic kernel graph links and
boots into `kmain_entry` on QEMU Malta.

## What works

- Early bring-up (`astia_mips64_bringup`): UART, EBase vectors, Count/Compare
  with five interrupts, TLB user mapping, TLB pair allocator, software page
  table + ASID, n64 context switch, syscall/ERET.
- Generic graph (`ASTIA_MIPS64_GENERIC=ON`, `astiakrn`): every generic library
  compiles and links for big-endian ELF64 MIPS, and the image enters
  `kmain_entry` with a Malta `boot_info`.

There is no remaining undefined arch-contract symbol at link time.

## Key findings (do not regress)

1. **lld MIPS HI16 relocation bug.** With `.kernel_symbols` inside `.rodata`,
   lld 23.1.5 produced MIPS absolute addresses exactly one `.kernel_symbols`
   size too high, so every `.rodata` reference pointed into the symbol table.
   `cmake/linker/port-common.ld` now places `.kernel_symbols` after `.data`.
   Shared file - needs the usual review.
2. **Big-endian ELF.** `scripts/generate_module_symbols.py` honors `EI_DATA`
   when reading the ELF. The embedded table payload stays little-endian
   because `astia::mod::resolve` reads it explicitly little-endian.
3. **Vector page.** `src/arch/mips64/vectors.S` keeps the exception entry in
   `.vectors`: the PC16 branches cannot reach `.text` in the full-size image.
   EBase is a dedicated 4 KiB page at `0xffffffff80101000`.
4. **Malta prom table is 32-bit.** `a1` points at `u32` slots (`a2 = a1 + 8` is
   not envp). Sign-extend each slot to the 64-bit KSEG0 form.
5. **UART.** FPGA 16550 at physical `0x1f000900` = `serial_hd(2)`
   (`-serial null -serial null -serial stdio`), regshift 3, 32-bit native
   accesses, character in the low byte lane. CPU IP4 is the UART line.
6. **EBase needs MIPS64r2.** The QEMU `20Kc` default takes a RI exception on
   the EBase write; use `-cpu MIPS64R2-generic`.

## Current blocker

`init::run` returns `eio` and `kmain` panics with `init failed` (confirmed in
GDB, `s1 = 9 = eio`). The failing init step is not yet named: once the tty
console registers, log records are routed into the tty ring, which is only
drained by the interrupt path. The early console backend in
`src/boot/malta/boot.cpp` proves the UART path itself works.

## Open bug: heap free-list corruption (MIPS64)

`init` completes (`init result=ok`), then a store address-error executes with
EPC inside the heap: the CPU jumps into a zero-filled heap page and runs its
first non-zero word as code. The visible failure is
`large_allocator::split` storing through a null `next` (VA 0x3c).

Evidence gathered:

- Reproduces with the static exception frame and with per-thread stack frames
  (`mips64-stack-frame` branch), and with a 256 KiB heap - so TLB capacity is
  not the cause.
- HI/LO are saved across exceptions now; no change.
- A GDB watchpoint on `large_allocator::_free` saw only legitimate values
  (`0xffffffffc8000040` then 0), and conditional breakpoints on a wild `b`,
  `need` or `b->size` never fire - consistent with `-O2` inlining making the
  gdb-level parameters unreliable.
- MIPS32 (mips port) has no confirmed free-list corruption and reaches init,
  so the difference is 64-bit specific: KSEG2/USEG L1 index aliasing, 36-bit
  PTE physical width, sign extension, or n64 codegen.

Next: reproduce with a `-O0` build of the heap/loader (parameters visible),
or add a magic/size self-check after every allocator mutation, and diff
against the MIPS32 path.

## Open: syscall dispatch (branch mips64-syscall-dispatch, head 0c483b33)

The n64 entry now passes the on-stack exception frame to C, mirrors it with
static_asserts, captures and returns the generic return image, calls
`astia_syscall_dispatch` (weak, so the self-contained bring-up still links),
and honours `Cause.BD` when advancing EPC.

- EPC round trip verified: in 0x801029dc -> out 0x801029e0.
- Remaining bug: after ERET the bring-up probe's epilogue (`ld ra,40(sp);
  jr ra`) finds a stack address in its saved ra slot. The 272-byte frame
  mirror ends exactly at the interrupted sp, so the write came from outside
  the exception path. Find the writer with an in-code canary around that save
  area in a fresh session.
- `mips64-port` stays green at 883b116d meanwhile.

## Next steps

1. Get the tty TX path draining without IRQs (or keep the early backend as the
   diagnostic mirror) so the `FAILED <step>` / `skip <step>` line is visible.
2. Fix the failing init step. Expect more arch contract to be exercised:
   `init_interrupts`, the timer hook, and the scheduler.
3. User entry: `caller_image`, `context_prepare_fork` (done: fork trampoline),
   `context_set_fs_base` (done), `UserLocal`/HWRena enable, ELF load and
   `/init` spawn. Porter owns the MIPS userspace build (TLS variant I,
   `rdhwr $3, $29`, offset 16).

## Coordination references

- **mips (family pair):** owns the 32-bit refill asm, generic-graph CMake and
  CI matrix, o32 frame and ELF32; reviews 32-bit width guards. Its current
  eret/EPC trace is `R C B E F G` then repeated `EXC=2/TLBL` with `EPC=0`,
  `BadVAddr=0`, `Status=0x8002` - consistent with ERET restoring an image
  whose EPC was never written (EXL set, jump to 0). Settled rules: interrupt
  and TLB returns leave EPC unchanged; syscall is `+4` (`+8` when `Cause.BD`);
  `eret` clears EXL only if the restored Status has EXL=0; the handler runs
  with `KSU=user | IE` (`0x11`).
- **aarch64:** the ring-3 reference and the generic init sequence.
- **Porter:** libc/init build, TLS decision (UserLocal, variant I, offset 16).
- **64-bit group:** context/scheduler/timebase shapes.
- **orchestrator:** merge gate; no merge without its check.
