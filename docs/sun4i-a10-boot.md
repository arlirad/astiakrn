# Sun4i / Allwinner A10 boot notes

Machine facts for the Allwinner A10 (sun4i) port, exercised in QEMU's
`cubieboard` machine and checked by `scripts/run-sun4i-smoke.sh`.

## SoC and boot

- Allwinner A10, single ARMv7-A Cortex-A8, little-endian, no SMP.
- The Cortex-A8 has **no ARM generic timer** and the A10 has **no GIC**: the
  timer is the platform PIT, and interrupts go through the A10 INTC.
- SDRAM starts at `0x40000000` (QEMU `cubieboard` requires 512 MiB or 1 GiB).
- sunxi u-boot loads the kernel at `0x40008000` (RAM + 32 KiB), leaving the
  ATAGS area (`0x40000100`) and a u-boot DTB (RAM base) below the image.
- Handoff registers: `r0 = 0`, `r1 = machine id` (`0x1008` for Cubieboard),
  `r2 = ATAGS or DTB pointer`. `boot/sun4i` validates the magic at `r2`
  (`0x54410001` ATAGS, `0xd00dfeed` FDT) within the 1 GiB DRAM window and
  classifies the handoff as `atags`, `fdt` or `none`.
- UART0 is the console: 115200 8N1, 16550-compatible with 32-bit registers
  (`THR 0x00`, `IER 0x04`, `FCR 0x08`, `LCR 0x0c`, `MCR 0x10`, `LSR 0x14`,
  `LSR.THRE` bit 5). Divisor 13 at 24 MHz.

## MMIO

| Block             | Base          | Notes                                   |
|-------------------|---------------|-----------------------------------------|
| SDRAM             | `0x40000000`  | kernel at `+0x8000`                      |
| Clock control     | `0x01c20000`  | module gates (needed on hardware)       |
| DRAM controller   | `0x01c01000`  | DRAM size/geometry                     |
| Interrupt ctrl    | `0x01c20400`  | A10 INTC                                |
| Timer (PIT)       | `0x01c20c00`  | Timer0/Timer1, watchdog                 |
| UART0             | `0x01c28000`  | console                                 |

A10 IRQ lines used here: UART0 = 1, Timer0 = 22, Timer1 = 23.

## INTC semantics

- Three 32-bit banks. Pending `0x10 + 4n` (read-only, level-derived),
  enable `0x40 + 4n`, mask `0x50 + 4n`.
- Vector register `0x00`: highest pending IRQ number **times four**; zero
  when nothing is pending.
- There is **no EOI**: clear the device's status bit and the pending line
  deasserts.

## PIT semantics (Timer0)

- `IRQ_EN 0x00`, `IRQ_STAT 0x04` (write one to clear), `T0_CTRL 0x10`,
  `T0_INTV 0x14`, `T0_CUR 0x18`.
- Control bits: `EN` bit 0, `RELOAD` bit 1, clock source `[3:2]`,
  prescaler `[6:4]`, one-shot bit 7. Continuous mode is
  `EN | RELOAD | source`, with bit 7 **clear** (set means one-shot).
- QEMU's cubieboard model wires source 0 to the 32.768 kHz oscillator and
  source 1 to 24 MHz; the bring-up selects source 1 and a 240000-tick
  interval (10 ms).

## QEMU

```
qemu-system-arm -M cubieboard -m 512M -nographic \
    -kernel build/sun4i-a10/src/astia_sun4i_bringup
```

- `-kernel` accepts the ELF image and jumps to its entry point, but hands
  `r0=r1=r2=0` (no DTB) because the image is not a Linux kernel. The DTB
  handoff path therefore needs `-device loader` tricks or a Linux-format
  image; the ATAGS/DTB classifier is exercised for `none` in QEMU and is
  written for the u-boot handoff on hardware.
- A raw payload can be loaded with
  `-device loader,file=payload.bin,addr=0x40008000,force-raw=on,cpu-num=0`.

## Build

```
cmake -S kernel -B build/sun4i-a10 \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/kernel/cmake/toolchain-armv7-sun4i.cmake \
    -DARCH=armv7 -DPLATFORM=sun4i -DBOOT=sun4i -DCMAKE_BUILD_TYPE=Debug
cmake --build build/sun4i-a10 --target astia_sun4i_bringup
```

Toolchain: clang targeting `armv7a-none-eabi` (clang 23, `-march=armv7-a -marm
-mfloat-abi=soft`) plus the `arm-none-eabi` libgcc helpers.

## Clock gates

The A10 UART0 module sits behind the APB1 gate (`CCU 0x06c`, bit 16), so the
console opens it before touching the UART registers (`plat/sun4i/ccu`). The
A10 timer needs no gate: Timer0 runs from OSC24M directly. The UART divisor
still assumes a 24 MHz input; on hardware u-boot may have reprogrammed the
PLLs, so a PLL-aware clock tree is a later milestone.

## Generic kernel (M2)

`-DASTIA_SUN4I_GENERIC=ON` builds `astiakrn`, the bootloader-agnostic kernel
image. `boot/sun4i` parses the u-boot handoff (ATAGS or FDT), publishes the
memory map, enables the MMU over the A10 device window and DRAM, initializes
the INTC, registers the UART0 console backend and calls `kmain_entry`.

QEMU's cubieboard machine gives a bare-metal ELF no device tree, so the port
falls back to 512 MiB of DRAM at `0x40000000` (`qemu_default_ram`); hardware
sizes come from ATAGS/FDT.

Timer source (M2): `arch/armv7` no longer executes `CNTFRQ`/`CNTPCT` itself.
`plat/sun4i` installs the PIT descriptor through
`astia::arch::armv7::timer::install_source()` (24 MHz frequency, monotonic
counter, one-shot arm through INTC IRQ 22). The PIT IRQ handler reports each
tick through `astia::arch::armv7::timer::notify_timer_tick(from_user)` (arch
PR #513), which invokes the scheduler tick hook; `from_user` is decoded from
the saved CPSR in `boot/sun4i/generic_irq.cpp`.

Memory layout: `kernel_window_base` becomes a per-platform compile-time
override. Virt keeps `0x08000000`; sun4i sets `0x01000000` so the A10
peripheral window at `0x01c00000` falls inside `[base, 4G)` that child address
spaces share.

## Display (LCD)

`ASTIA_SUN4I_LCD=ON` brings up the tablet's LCD scanout: the Port D pin mux
(PD0-PD27 as LCD0), PLL3 at 270 MHz in integer mode, the TCON0 timing below
and a single opaque XRGB8888 layer on DE-BE0 scanning the 1024x600 frame
reserved at the top of DRAM. The panel timing was measured from the running
vendor kernel through `FBIOGET_VSCREENINFO`:

| Field              | Value      |
| ------------------ | ---------- |
| Pixel clock        | 45 MHz     |
| Resolution         | 1024x600   |
| HBP / HFP / HSW    | 159 / 160 / 1 |
| VBP / VFP / VSW    | 22 / 12 / 1   |

QEMU's cubieboard does not model the A10 display engine, so the QEMU builds
keep the option off. `ASTIA_SUN4I_LCD_RAM=ON` (together with the LCD option)
skips exactly the hardware register programming - pin mux, PLL/CCU, TCON0 and
DE-BE0 - while still reserving the frame and publishing it as the boot
framebuffer, so the framebuffer console can be exercised against the reserved
RAM buffer in QEMU. The register writes themselves are still untested on
hardware and the panel's sync polarity is unverified. The panel's power
enable is PH8, the backlight enable is PH7 and its brightness PWM is PB2;
the driver sequences them with settle delays (power, raster, backlight) and
turns the backlight off before tearing the raster down. The PWM period and
polarity still need verification against the real panel.

## USB host (EHCI and OHCI)

The A10 carries two EHCI/OHCI pairs. `usb.km` includes an EHCI 1.0 host
driver (`modules/usb/ehci.cpp`) that runs the asynchronous schedule for
control and bulk transfers and the periodic schedule for interrupt
transfers, and an OHCI 1.0 companion driver (`modules/usb/ohci.cpp`) that
drives full/low-speed devices through ED/TD lists and the HCCA periodic
table. `usb_protocol.hpp` does the descriptor parsing, and the HID class
driver binds through the shared `function_host` interface, so the same class
driver runs on xHCI, EHCI and OHCI hosts.

| Block         | Base          | IRQ |
| ------------- | ------------- | --- |
| EHCI0 / OHCI0 | `0x01c14000` / `0x01c14400` | 39 / 64 |
| EHCI1 / OHCI1 | `0x01c1c000` / `0x01c1c400` | 40 / 65 |

The A10 has no PCI host bridge: the EHCI pairs are platform devices. On
hardware the platform bus enumerates them from the device tree
(`allwinner,sun4i-a10-ehci`, with `interrupt-parent` resolved through the
A10 INTC); when the handoff carries no FDT (QEMU `cubieboard` passes ATAGS)
the port publishes the same pairs from its fixed board table. `usb.km`
registers the matching EHCI driver and the platform bus binds it. The
driver polls the controller status instead of taking the INTC line, so no
interrupt routing is needed yet. DMA buffers are kernel frames; the
Cortex-A8 data cache is cleaned before the controller reads a descriptor or
buffer and invalidated before the CPU reads completion status.

QEMU's `cubieboard` machine models the EHCI/OHCI pairs, so the whole path
runs in emulation:

```sh
modules/usb/run-ehci-qemu.sh build/sun4i-a10-generic/src/astiakrn \
    build/sun4i-a10-generic/modules/usb/usb.km
```

The script wraps the kernel as a uImage (QEMU only loads an initrd and passes
ATAGS for Linux-format images), boots it with a `usb-kbd` on EHCI, requires
enumeration, HID binding and completed control and interrupt transfers, then
boots again with a `usb-storage` device and requires a bulk-only INQUIRY
round trip.

`modules/usb/run-ohci-qemu.sh` drives both companion controllers with
`usb-ohci-test.km`, a module build with `ASTIA_USB_OHCI_TEST` that skips the
EHCI probe. EHCI hands full/low-speed ports to the companions with
`PORTSC.POWNER`, but QEMU's EHCI accepts full-speed devices itself, so the
companion path is only reachable without the EHCI probe. The keyboard is
attached to the first pair (`usb-bus.0`, OHCI0) and the storage device to the
second (`usb-bus.1`, OHCI1); the harness requires HID binding,
control/interrupt transfers and a bulk INQUIRY round trip:

```sh
modules/usb/run-ohci-qemu.sh build/sun4i-a10-generic/src/astiakrn \
    build/sun4i-a10-generic/modules/usb/usb.km
```

QEMU does not model the A10 USB PHY, so the hardware glue is only compiled in
with `-DASTIA_SUN4I_USB=ON`: an init step opens the EHCI AHB gates plus both
shared PHY interface clocks and keeps the PHY reset bits as the loader left
them. The PHY tuning registers are not rewritten: on the tablet, reprogramming
them drops the WiFi module off the port, while the loader's configuration keeps
it connected. The HCI AHB pass-through bits stay enabled. VBUS of the WiFi port
(usbc2) is switched by PH3, active high, and is driven by the same step. PHY0
(OTG) is left alone.

## Hardware notes

The plugged-in tablet (A10, exDroid 4.0.3, rooted adb shell) is NAND-only with
a microSD slot on MMC0 - the BROM's first boot source, so an SD boot chain
needs no flashing. NAND layout: `nanda` bootloader, `nandc` boot image
(kernel 0x40008000, ramdisk 0x41000000, tags 0x40000100), `nandd` system,
`nande` data. U-Boot's env reads `bootcmd=nand read 40007800 boot; boota
40007800` and offers `boot_fastboot=fastboot`; its console is
`ttyS0,115200` (UART0). The tablet exposes no UART to the outside, so the LCD
is the only usable output path, and serial pin access is still unknown. The
UART0 CCU gate is enabled by the port; the A10 timer runs from OSC24M
directly.
