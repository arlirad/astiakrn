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
