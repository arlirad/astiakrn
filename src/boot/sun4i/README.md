# sun4i boot handoff

The Allwinner A10 port is entered by U-Boot (or any ARM bootloader that
follows the Linux ARM boot protocol) with the preserved registers of
`arch/armv7/start.S`:

    r0 = 0
    r1 = machine id
    r2 = pointer to ATAGS or a flattened device tree

`early_main.cpp` reads the magic at `r2` for its diagnostic line, and
`handoff.cpp` turns the blob into `astia::boot::boot_info`, which
`generic_boot.cpp` hands to the generic kernel.  The U-Boot handoff lives
entirely in this directory:

- `handoff.cpp` / `handoff.hpp` - `parse()` validates that the pointer is
  aligned and inside the A10 DRAM window before touching it, then parses the
  blob:
  - ATAGS (`ATAG_CORE` 0x54410001): `ATAG_MEM` memory ranges,
    `ATAG_CMDLINE`, and `ATAG_INITRD2` (0x54420005) for the ramdisk.
  - FDT: `memory` nodes, the UART0 console node, and `/chosen`:
    `bootargs` (the command line), `linux,initrd-start` /
    `linux,initrd-end` (the ramdisk), and `rng-seed` (per-boot entropy
    installed into the ARMv7 boot random seed; QEMU's cubieboard has no
    FDT of its own, so this only fires when the handed-over DTB carries it).
- `generic_boot.cpp` - copies the parsed memory regions, initrd and command
  line into the generic boot info.

No U-Boot-specific code lives outside `src/boot/sun4i`:
`src/plat/sun4i/board.hpp` only records the board constants (the DRAM window
and the load address U-Boot uses), and the ARM arch port supplies the entry
sequence in `src/arch/armv7`.

## Platform directory naming

The QEMU `virt` ports share one platform root with per-architecture
subdirectories: `src/plat/virt/arch/<arch>` and `src/boot/virt/arch/<arch>`
(`aarch64`, `armv7`, `riscv32`, `riscv64`, `x86_64`).  Board-specific
platforms keep their own directory (`sun4i`, `malta`, `pseries`, ...).
