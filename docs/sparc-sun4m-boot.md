# SPARC V8 sun4m early boot stage

This document describes the SPARC V8 bring-up stage for the QEMU SS-5
(`sun4m`) target added for `ARCH=sparc PLATFORM=sun4m BOOT=sun4m`. It is a
stage, not a full kernel boot: it takes over the firmware handoff, installs
its own trap table, its own SRMMU identity map, its own Slavio interrupt
routing, proves a periodic timer interrupt path, returns from a software
trap and halts on a deliberate MMU fault.

## Target and boundary

The target is built through the normal kernel selection:

```sh
export ASTIA_SPARC_BINUTILS=/path/to/sparc-binutils/install-sparc-elf
cmake -S kernel -B kernel/build/sparc-sun4m -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-sparc-sun4m.cmake \
  -DARCH=sparc -DPLATFORM=sun4m -DBOOT=sun4m
cmake --build kernel/build/sparc-sun4m --target astia_sparc_bringup
```

The QEMU machine is `SS-5` (SPARCstation 5, sun4m, OpenBIOS firmware):

```sh
qemu-system-sparc -M SS-5 -nographic -monitor none \
  -kernel kernel/build/sparc-sun4m/src/astia_sparc_bringup
```

The stage does exactly this:

1. Enters at physical `0x4000` with the firmware's SRMMU context active,
   keeps traps enabled with every interrupt masked, and takes over the
   register file (ring flush, single-invalid-window WIM).
2. Installs its own 4096-byte-aligned trap table with window spill/fill
   handlers.
3. Parses the Sun romvec handoff: magic, version, firmware putchar, the
   device-tree root, `/memory` ranges, the ttya ESCC, the Slavio counter and
   interrupt-controller windows, and the CPU clock.
4. Builds a 4 KiB-granule SRMMU identity map for RAM and the on-board I/O
   window and enables it in its own context.
5. Masks all Slavio sources, arms the system timer, routes it to the boot CPU
   and proves five timer interrupts through the Slavio interrupt
   controller.
6. Executes a deliberate `ta 0x42` (recorded and returned from), then
   touches an unmapped address; the fatal reporter prints the SRMMU fault
   state and powers the machine off.

Explicit non-goals for this stage: the generic kernel graph, C dispatch
inside interrupt context, a scheduler, SMP, userspace, D-cache and I-cache
maintenance policy, general-purpose SRMMU mapping changes after activation,
device DMA/IOMMU, SBus devices, and any other platform.

## Toolchain

Clang 23.1.5 has the SPARC backend and both compiles and assembles SPARC
(big-endian, ELF32, `sparc-unknown-elf`). No LLVM linker implements SPARC:
`ld.lld` reports `unknown emulation: elf32_sparc`, and the host GNU
binutils only supports x86 targets. Linking therefore uses GNU ld from a
`sparc-elf` binutils installation, and the toolchain file drives it
directly (`CMAKE_CXX_LINK_EXECUTABLE`), because the Clang driver otherwise
delegates to the host `gcc`, which passes x86 emulation options to the
linker.

The binutils used for this port were built from source without root:

```
binutils 2.47
configure --target=sparc-elf --prefix=<prefix> \
  --disable-nls --disable-werror --disable-gdb --disable-gprof \
  --disable-gold --disable-sim --disable-libdecnumber --disable-readline
make -j$(nproc) && make install
```

`ASTIA_SPARC_BINUTILS` points at the installation prefix; the smoke script
prepends its `bin/` to `PATH`.  The shared source tarball and the builds live
under `/home/tymk/Projects/_prg/tools/sparc-binutils/` (`src/`,
`build-sparc-elf/`, `install-sparc-elf/`) so the SPARC and SPARC64 ports
download binutils once.  Because the toolchain file overrides the global
C/C++ link rule, host tests must be built in a separate build tree (the
usual `build-tests` configuration).

GNU cross-GCC A/B requires two explicit integration choices: its target
configuration must select big-endian through the compiler's supported target
flags (the generic shared endian flag spelling is not accepted by every GNU
SPARC driver), and the freestanding link must add the matching `libgcc`
runtime explicitly for compiler helpers. The Clang wrapper currently links
with GNU `sparc-elf-ld` directly and does not need the GCC runtime for this
stage; a GCC-based wrapper should set `CMAKE_CXX_STANDARD_LIBRARIES` or an
equivalent target link option to its `-lgcc` path.

Clang finds no C++ standard library for `sparc-unknown-elf`. The stage only
uses freestanding headers (`<new>`, `<type_traits>`, `<concepts>`,
`<cstdint>`, `<cstddef>`), so the toolchain file borrows the host libstdc++
headers as system includes (`ASTIA_CXX_STD_INCLUDE` overrides the search).

The SRMMU page size is 4 KiB, selected with
`ASTIA_PAGE_SIZE_OVERRIDE=4096` from the toolchain flags rather than a local
`__sparc__` case in `common.hpp`: the architecture-case chain is owned by the
shared port branch.  `common.hpp` already falls back to a 64-bit
`wide_bytes_t` when the target has no `__int128` (the `_zib`/`_yib` literals
are then unavailable).

## QEMU load and entry contract

`hw/sparc/sun4m.c` loads an ELF `-kernel` image with
`translate_kernel_address()`, which subtracts `0xf0000000` from every load
address, and OpenBIOS enters the client at the fw_cfg kernel address
`0x4000`. The stage therefore links with VMA `0x4000` (its identity
address) and LMA `0xf0004000`:

```
LOAD  VirtAddr 0x00004000  PhysAddr 0xf0004000
```

The entry point is `0x4000`; the trap table is 4096-byte aligned.

The same file fixes the rest of the low-memory layout: the kernel command
line page at `0x7ff000` (`CMDLINE_ADDR`) and the initrd at `0x800000`
(`INITRD_LOAD_ADDR`). These are compile-time QEMU constants, not
command-line options, so the image must end at or below `0x7ff000`; QEMU
refuses to start when a load segment overlaps ("Some ROM regions are
overlapping"), and an image reaching `0x800000` would overwrite the initrd.
`cmake/linker/sun4m-sparc.ld` asserts the limit. The early bring-up stage
fits in Debug, but the full generic kernel does not: build sun4m generic
kernels with `-DCMAKE_BUILD_TYPE=RelWithDebInfo` (or `Release`).

OpenBIOS hands over the Sun-compatible romvec in `%o0` and the debug vector
in `%o1` (`arch/sparc32/switch.S` in OpenBIOS). The romvec is the v0
compatibility vector (`struct linux_romvec`): magic `0x10010407` at offset
`0x00`, version at `0x04`, the v0 memory lists at `0x10`, the node
operations pointer at `0x1c`, stdin/stdout at `0x48`/`0x4c`, the blocking
`putchar` at `0x54`, and the v2 device operations after that. Node
operations are `nextnode`, `child`, `proplen`, `getprop`, `setprop`,
`nextprop` in that order. The root node is `nextnode(0)`; `child()`/`nextnode()`
return `0` or `-1` at the end.

Observed on QEMU 11.1.4 / OpenBIOS 1.1:

| Property | Value |
| --- | --- |
| romvec | `0xffda03d4` |
| root name | `SUNW,SPARCstation-5`, `compatible = "sun4m"` |
| root `#address-cells`/`#size-cells` | `2` / `1` |
| root `clock-frequency` | `0x0a21fe80` (170 MHz) |
| `/memory` `reg` | four 32 MiB banks at `0x0`, `0x2000000`, `0x4000000`, `0x6000000` |
| console | `/obio/zs@0,100000:a`, PROM VA `0xffdd3000`, physical `0x71100000` |
| `/obio` children | translated with an on-board I/O base of `0x71000000` |
| counter node `reg` | `0x71d00000` (per-CPU timers), `0x71d10000` (system timer) |
| interrupt node `reg` | `0x71e00000` (CPU slave), `0x71e10000` (master) |

The firmware is IEEE 1275 Open Firmware, not a flattened device tree, so
the shared FDT walker does not apply. The ttya console is a Zilog 8530
(ESCC), not an NS16550: channel A is at `base + 4` (control) and
`base + 6` (data) with the QEMU `it_shift = 1` layout.

## Register windows

The microSPARC-II implements eight windows. The firmware hands over a
window state whose invalid-window mask its own overflow handler cannot
always service, so `start.S` takes over the register file:

1. Write `WIM = 0` and flush the ring with seven `save`s from a scratch
   depth, seeding every window's `%o6` inside the stage stack, then seven
   `restore`s.
2. Install the trap table in `%tbr`.
3. Set `WIM` to the single invalid window the ring contract requires
   (`1 << ((CWP - 1) mod 8)`).

`window.S` implements the spill/fill pair: on overflow the handler enters
the next window, pushes its image onto the kernel-owned spill LIFO, and
rotates `WIM` right; on underflow it rotates `WIM` left, pops the image,
reloads the window and returns to re-execute the `RESTORE`. On SPARC V8 a
trap always advances CWP, so the trap window itself may be the invalid one -
the handlers account for that.  The LIFO lives in the thread context (one
per-window stack with an incarnation depth), so a spill never stores through
`%sp` and a fill never reads it - the ring-3-controlled stack is no longer a
window spill area.

## SRMMU identity map

The SPARC V8 reference MMU walks a context table, then three page-table
levels, terminating in 4 KiB PTEs:

| Level | Index | Entries | Coverage per entry |
| --- | --- | --- | --- |
| context | context register | 256 | 4 GiB |
| L0 | VA[31:24] | 256 | 16 MiB |
| L1 | VA[23:18] | 64 | 256 KiB |
| L2 / PTE | VA[17:12] | 64 | 4 KiB |

A table descriptor is `(table_address >> 4) | 1`; a PTE is
`(physical_address >> 4) | 2 | access << 2 | referenced | modified |
cacheable`. The access field is `{no-read, execute, write}`; `3` is
read/write/execute and `1` is read/write without execute. The stage maps
all of RAM cacheable and the on-board I/O window uncached.

Activation order matters: the context and context-table registers may only
be changed while the MMU is off. Writing the context register under the
firmware's active tables pulls the mapping out from under the running code
(observed as an instruction access error). The stage therefore builds all
tables first, disables the MMU, programs context 1 and the context-table
pointer, flushes the TLB, and re-enables with the enable bit set and the
boot-mapping/no-fault bits clear.

The ESCC itself is not reprogrammed after the switch: the stage reuses the
console initialization OpenBIOS already performed and only changes the
address it writes through (PROM mapped before the switch, physical after).

## Traps and interrupts

The trap table has 256 entries of 16 bytes. The common entry keeps `%l1`
and `%l2` (the PC and nPC the hardware writes into the trap window), saves
the globals and PSR on the interrupted stack, and calls the C dispatcher.
Interrupts (`tt` `0x11`-`0x1f`) also go through the common entry; the C
dispatcher handles them in place and the entry returns through `RETT`.

The Slavio master controller routes source 19 (system timer) to interrupt
level 10, which is trap type `0x1a`. The system timer at `0x71d10000`
increments by 512 every 500 ns; a limit of `0x9c4000` is a 10 ms interval.
Reading the limit register clears the interrupt, and writing it re-arms the
next interval. The master controller's bit 31 is a global disable rather
than a source, so masking uses `0x7fffffff`.

The common trap entry calls the C dispatcher. SPARC V8 register-window spill
relies on nested window-overflow traps, and QEMU refuses any trap while
`PSR.ET` is clear (a trap handler runs with traps disabled), aborting with
"Error state". Handlers therefore stay shallow: the free-window budget is
one more than the depth of the interrupted call chain, and the interrupt and
fatal paths only call leaf code (the fatal reporter is forced-inline direct
ESCC output). The generic kernel's `context_switch` carries the whole ring
(all eight windows plus `WIM`) across a thread switch, so a switch from
inside a trap no longer leaves the resumed thread with the trap path's
window registers (docs/sparc-v8-window-protocol.md section 5). The trap
stack depth counter is still global, not per thread.

The ragged edge of the ring is also why `start.S` seeds every window's `%o6`
inside the stage stack - those values are the real stack pointers a returning
window needs - and seeds the boot spill LIFO with the flushed window images.

## Lance Ethernet

The generic sun4m kernel drives the on-board AMD Lance behind the LEDMA SBus
DMA controller (`src/plat/sun4m/arch/sparc/lance.cpp`). The Lance register pair is
at `0x78c00000` (RDP at +0, RAP at +2), the LEDMA registers are the four
32-bit words at `0x78400010`, and the IOMMU is at `0x10000000`; the Lance DMA
request is Slavio source 16, routed to level 6. The driver owns the IOMMU
page table for now: it maps its own DMA allocation into a 16 MiB DVMA window
(`dmaregs[3] = 0xff000000`), because the Lance only emits 24 address bits.

The rings are the classic 8-byte Lance RMD/TMD descriptors, 16 entries each,
with the initialization block holding the MAC address, an accept-all
multicast filter, the ring pointers and the packet buffers. The SS-5 has no
MAC PROM and the OpenBIOS `le` node exposes no MAC property, so the driver
programs a stable locally administered address (`02:53:75:6e:34:6d`).

The boot self-test (`lance: selftest: ...`) registers a temporary Ethernet
link through the net driver bus, transmits one ARP request for the QEMU
user-mode gateway (10.0.2.2) from 10.0.2.15, and asserts the gateway's reply
on the receive path. It also reports the Slavio source-16 pending bit before
and after servicing the rings. The interrupt source is enabled only after
that exchange has acknowledged every condition, because the port's trap entry
cannot yet nest a device interrupt under a deep kernel call chain without
exhausting the three-level trap budget. The handler itself stays shallow
(acknowledge CSR0, record the event); draining the rings and running the net
stack from an interrupt remains deferred work for the trap path.

## Verification

`scripts/run-sparc-sun4m-smoke.sh` configures, builds and boots the image,
then asserts the ELF shape (ELF32, SPARC, `ET_EXEC`, entry `0x4000`,
`PhysAddr = 0xf0000000 + VirtAddr` for every LOAD segment, 4096-byte trap
table alignment) and the serial markers:

- the handoff summary (`magic`, version, memory banks, console, Slavio
  bases) and `HANDOFF OK`
- `MMU ON` with `control=0x04000001 context=0x00000001`
- `TRAPS READY`, `TIMER ARMED`, `delivered=0x00000005`, `TIMER TICK OK`
- the software trap: `probe: traps=0x00000001 last=0x000000c2` followed by
  `TRAP RETURNED` (the handler resumes after the `ta`)
- the MMU fault: `EXCEPTION type=0x00000009` with `tbr=0x00005090` and
  `fault: sfsr=0x... sfar=0x40000000`, then `EXCEPTION HALT`

The machine powers off through the Slavio power-down register, so QEMU
exits cleanly.

`tests/sparc_timer_test.cpp` covers the Slavio limit conversion and its
saturation on the host (`astia_sparc_timer_test`).
