# MIPS64 userspace handoff

State: the MIPS64 Malta port is merged on main; `mips64-port` tracks main.
The bring-up smoke passes, and the generic kernel boots real N64 userspace
(`/sbin/init` plus daemons) on QEMU Malta.

## What works

- Early bring-up (`astia_mips64_bringup`): FPGA UART, EBase vectors with
  per-thread stack frames, Count/Compare with five interrupts, 4 KiB TLB
  user mapping, TLB pair allocator, software page table + ASID, n64 context
  switch with the full CP0 set, register canary, syscall/ERET.
- Generic graph (`ASTIA_MIPS64_GENERIC=ON`): the whole generic kernel links
  for big-endian ELF64 MIPS, completes its init sequence on Malta
  (`init result=ok`), and runs init in user mode with demand-faulted pages:
  syscalls are dispatched (spawnve, waitpid), daemond is spawned and idles.
- Big-endian ELF64 module loading: the resident devfs is a BE ELF64 ET_REL
  module (`SHT_RELA` with R_MIPS_26/32/64/HI16/LO16/HIGHER/HIGHEST) loaded by
  the normal module path - there is no MIPS64 builtin-devfs fallback - and it
  mounts /dev (`mod: devfs resident rc=0`).

## How to run

- Bring-up: `kernel/scripts/run-mips64-malta-smoke.sh`.
- Userspace stage: set `ASTIA_MIPS64_INITRD=<initrd>` for the same script,
  which then builds `astiakrn` and asserts `init launched pid=1` and
  `daemond started`. It boots with:
  `qemu-system-mips64 -M malta -cpu Loongson-3A4000 -m 256M -display none
  -monitor none -serial null -serial null -serial stdio -no-reboot -nic none
  -initrd <initrd> -kernel <build>/src/astiakrn`.
- CPU: MIPS64r2 is required (CP0 EBase). User entry additionally needs
  `Config3.ULRI` for the UserLocal TLS register, so use `-cpu
  Loongson-3A4000`; `MIPS64R2-generic` and `24Kf` lack it and user entry is
  refused, while `P5600`/`I7200` are 32-bit models that cannot run this n64
  kernel.

## Key findings (do not regress)

1. **lld MIPS HI16 relocation bug.** With `.kernel_symbols` inside `.rodata`,
   lld mis-computed absolute addresses by exactly that section's size.
   `port-common.ld` now places `.kernel_symbols` after `.data`.
2. **Big-endian ELF.** `generate_module_symbols.py` honours `EI_DATA`; the
   embedded table payload stays little-endian for `astia::mod::resolve`.
3. **Vector page.** The entry code stays inside `.vectors`: the PC16 branches
   cannot reach `.text` in a full-size image.
4. **Exception frame completeness.** Every register the restore touches must
   be saved: `$at` was missing once, and EPC/Cause/Status were missing later
   (caught by the in-code canary). A missed field resumes with stale values.
5. **Malta prom table is 32-bit.** `a1` points at `u32` slots (`a2 = a1 + 8`
   is not envp); sign-extend each slot.
6. **Console UART.** The FPGA 16550 is `serial_hd(2)`
   (`-serial null -serial null -serial stdio`), registers 8 bytes apart
   (regshift 3), 32-bit native MMIO, character in the low byte lane.
7. **Direct-mapped heap.** The heap lives in the KSEG0 window so an exception
   handler can never take a nested TLB fault (which used to ERET out of the
   outer handler and clear EXL).
8. **User entry Status.** Keep EXL set and let ERET switch mode; set UX (n64
   instructions) and CU1 (userspace FPU).
9. **Init fixture.** Link with `PHDRS { text PT_LOAD FILEHDR PHDRS }` and
   `-z max-page-size=4096` so the ELF and program headers sit inside the first
   LOAD (valid AT_PHDR), and no PT_INTERP for the static image.

## Open follow-ups

- #575: MIPS port review tracker (remaining mediums and doc items).
- #598: KSEG2 alias enforcement for user addresses.
- #629: faulting userspace fixture for the signal path.
- #636: MIPS64 ELF relocation edge cases.
- #441: timer-driven RCU/scheduler lifetime crash.
- #483: 32-bit ABI marker coverage.
- `in_interrupt` per-thread trap state: parked for riscv32's design.
