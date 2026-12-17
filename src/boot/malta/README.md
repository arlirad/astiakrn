# Malta MIPS64 bring-up

Self-contained early-boot stage for `qemu-system-mips64 -M malta` (big-endian).

Build and run it with the smoke script:

```sh
kernel/scripts/run-mips64-malta-smoke.sh
```

The script configures the kernel with
`kernel/cmake/toolchain-mips64-malta.cmake` (clang + ld.lld,
`--target=mips64-linux-gnuabi64`), builds `astia_mips64_bringup`, and boots it.

## What the stage proves

1. The image is loaded through KSEG0 at `0xffffffff80100000` and the entry
   clears Status.ERL/BEV before touching MMIO.
2. The console works: the Malta FPGA 16550 UART is at physical `0x1f000900`
   (KSEG1 `0xffffffffbf000900`), wired to `serial_hd(2)`. Its registers are
   eight bytes apart (regshift 3) and must be accessed as 32-bit native words;
   on this big-endian bus the character travels in the low byte lane.
3. `__vector_table` is installed in CP0 EBase and is 4 KiB aligned.
4. CP0 Count/Compare delivers five timer interrupts through the general
   exception vector, each acknowledged by rearming Compare, and the stage then
   halts in a `wait` loop.

## Roadmap to /init

The bring-up stage is a stepping stone; the goal is the generic kernel graph
reaching `kmain_entry` and spawning `/init`.

- **M0 - generic build branch (done, f6896386):** `ASTIA_MIPS64_GENERIC` and the
  arch-contract link inventory.
- **M1 - low-level arch (done):** CP0/TLB encodings, TLB user-map proof,
  two-level software page table, ASID allocator, TLB pair allocator,
  cooperative n64 context switch, and a syscall/ERET proof.
- **M2 - arch contract + boot glue (in progress):**
  - overlay headers `include/arch/mips64/astia/arch/`: `interrupt_frame.hpp`,
    `exception_frame.hpp`, `syscall_image.hpp`, `signal_context.h`,
    `raw_syscall.h`;
  - TLB-backed `page_map` adapter and `kernel_page_map()`;
  - `layout.cpp`, `cpu.cpp`, `interrupts.cpp`, timer hooks, `tls.cpp`, signal
    context, `user_layout.hpp` policy;
  - `boot_malta`: early boot, `boot_info` from Malta (memory from `a3`, initrd
    from the `a1` prom table strings), init steps.
- **M3 - generic graph:** every TU compiles for MIPS64, `astiakrn` links, and
  `kmain_entry` is reached with a non-empty memory map.
- **M4 - init:** `/init` is spawned and reaped. Needs Porter's MIPS64
  userspace build and the UserLocal TLS lane.
- **M5 - CI:** a Malta MIPS64 job for the bring-up smoke and boot tests
  (astiakrn#354).

Known blockers: the musttail shared-core fix (astiakrn#379), the MIPS64
libc/init build lane (Porter), and Malta ISA IRQ routing for device drivers.

## QEMU command line

The smoke script runs:

```sh
qemu-system-mips64 -M malta -cpu MIPS64R2-generic -m 256M \
    -display none -monitor none \
    -serial null -serial null -serial stdio \
    -no-reboot -nic none -kernel <image>
```

Two details matter:

- The FPGA UART is the *third* serial port, so the first two must be
  consumed (`-serial null -serial null`) for the console to reach stdio.
- EBase needs a MIPS64r2 CPU; the `20Kc` default of `qemu-system-mips64` does
  not implement it and takes a reserved-instruction exception on the first
  boot instruction.
- Userspace needs `Config3.ULRI` for the UserLocal TLS register (`rdhwr $29`);
  use `-cpu Loongson-3A4000` (a 64-bit MIPS64r2 model with ULRI) for init
  smokes. `MIPS64R2-generic` lacks ULRI, so `context_prepare_user_start`
  refuses user entry on it, while `24Kf`, `P5600` and `I7200` are 32-bit QEMU
  models that cannot run this n64 kernel at all (no serial output).
