# PSP (Allegrex) port

`ARCH=mips PLATFORM=psp BOOT=psp` targets the Sony PSP: an Allegrex CPU
(little-endian, MIPS II base), RAM at physical `0x08000000`, and no TLB.
Tracking issue: #485.

There are two images:

- `astia_psp_bringup` puts a text console on the framebuffer and on Uart4,
  takes five system timer interrupts through the interrupt controller, and
  checks a syscall round trip. It runs on the PSP-1000 (01g, 32 MiB).
- `astiakrn` with `ASTIA_MIPS_GENERIC=ON` is the generic kernel. It needs
  the PSP-2000 (02g) and its 64 MiB, and boots init and daemond from an
  initrd packed into the same IPL blocks.

## Building

```sh
cmake -S . -B build/mips-psp -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-mips-psp.cmake \
    -DARCH=mips -DPLATFORM=psp -DBOOT=psp
cmake --build build/mips-psp --target astia_psp_bringup
```

The build also runs `scripts/psp/check-allegrex-isa.py` on the image and
packs it into IPL blocks with `scripts/psp/mkkbooti.py`, giving
`build/mips-psp/src/astia_psp_bringup.kbooti`. The packer needs the `openssl`
command.

The generic kernel:

```sh
cmake -S . -B build/mips-psp-generic -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-mips-psp.cmake \
    -DARCH=mips -DPLATFORM=psp -DBOOT=psp \
    -DASTIA_MIPS_GENERIC=ON -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DASTIA_PSP_INITRD=/path/to/initrd.cpio.zst
cmake --build build/mips-psp-generic --target astiakrn
```

This gives `build/mips-psp-generic/src/astiakrn.kbooti`. It has to be
MinSizeRel: the IPL loader reads at most 1024 blocks (about 3.8 MiB), and a
Debug kernel alone is over that. The initrd goes after the image behind a
small header. If it's zstd, compress from a file, not a pipe (the kernel
needs the content size in the frame header), and keep the window small
(`--zstd=wlog=17`).

Memory layout of the generic kernel:

| range | use |
|---|---|
| `0x08000000-0x08800000` | kernel image, then the initrd |
| `0x08800000-0x0A000000` | user window (24 MiB) |
| `0x0A000000-0x0AC00000` | kernel heap (12 MiB) |
| `0x0AC00000-0x0C000000` | page frames |

With no TLB, user processes take turns in the window. Each process has
its own frames, and switching to it copies its pages into the window and
the previous owner's pages back out (`src/arch/mips/page_map_nommu.cpp`). So
a process sees its own addresses, but:

- memory shared between processes (`MAP_SHARED` of the same pages) doesn't
  work, because each side gets its own copy;
- fork doesn't work, since it relies on copy-on-write faults; use
  `posix_spawn`/`spawnve`;
- the PSP user build has no real TLS, so processes are single-threaded.

Kernel heap pages that a process maps (AIO rings) are copied into the window
on each entry to user mode and back out on the next exception.

Code is generated for `-march=mips2`. Allegrex decodes MIPS32's SPECIAL2
instructions (`mul`, `madd`, `clz`, ...) as other instructions or as a halt,
and `ldc1`/`sdc1` as VFPU loads, so a `mips32` build would boot and then go
wrong far from the cause. The ISA check catches that at build time.

## Running in jpcsp

jpcsp can boot the image through its LLE path (`--reboot`), which loads
`kbooti.bin` from the working directory the way a PSP-1000 loads an IPL from
a Pandora Memory Stick. This needs a jpcsp build with
`scripts/psp/jpcsp/0001-uart4-console-and-exit.patch`, which prints Uart4
output on stdout and lets the guest exit with a status code.

On an aarch64 Linux host, the steps were:

```sh
git clone https://github.com/jpcsp/jpcsp && cd jpcsp   # tested at 00ac4d6
git apply /path/to/kernel/scripts/psp/jpcsp/*.patch
# jpcsp bundles x64 LWJGL natives only; swap in the arm64 ones.
for m in lwjgl lwjgl-glfw lwjgl-opengl lwjgl-openal; do
    curl -sSfL -o lib/lwjgl-3.2.3/$m-natives-linux.jar \
        https://repo1.maven.org/maven2/org/lwjgl/$m/3.2.3/$m-3.2.3-natives-linux-arm64.jar
done
ant -f build-auto.xml jar
```

Then:

```sh
ASTIA_JPCSP_DIR=/path/to/jpcsp scripts/run-psp-jpcsp-smoke.sh
ASTIA_JPCSP_DIR=/path/to/jpcsp ASTIA_PSP_INITRD=/path/to/initrd.cpio.zst \
    scripts/run-psp-jpcsp-smoke.sh
```

The first boots the bring-up image. The second boots the generic kernel
with the initrd and expects init to start daemond, and daemond to run a unit
that prints `hello from astia on psp` and exits 0. The initrd has to hold
`/sbin/init`, `/sbin/daemond`, a unit in `/etc/daemond/` that runs the
program, and `/etc/astia/dev-root`: without that marker the root is
read-only and daemond can't create its control socket. The kernel panics
with "init terminated" after init exits, so the script checks the log, not
the exit code.

It needs an X11 display. It has only been run under Xwayland, with
`ALSOFT_DRIVERS=null` set by the script because the container has no sound
device. A run takes about 7 seconds.

## What jpcsp can't test

jpcsp models enough of the hardware for bring-up, but:

- no TLB, no user mode, and CU bits aren't enforced, so user/kernel isolation
  can't be tested;
- only interrupts, `syscall` and `break` raise exceptions, so address errors,
  reserved instructions and FPU exceptions can't be tested;
- MMIO is only reachable from code running in `0x88000000-0x887FFFFF` (or the
  range the IPL loader registered), so the kernel has to stay in the first
  8 MiB of RAM;
- the IPL loader registers every address of the range its blocks cover in a
  Java set, so a block far from the others runs jpcsp out of memory, and a
  block whose length isn't a multiple of 4 loses its tail;
- the IPL leaves Status.ERL set, and jpcsp delivers no interrupt until it is
  cleared.

Nothing here has run on a real PSP yet.

## Allegrex details the code depends on

- One exception vector at EBase, which is CP0 register 25. There's no
  +0x180 general vector.
- `mfc0`/`mtc0` have no `sel` field.
- For `syscall`, EPC points at the instruction, and CP0 register 21 holds the
  code shifted left by 2 (checked in jpcsp by the bring-up probe).
- System timer 0 (`0xBC500000`, IRQ 15) needs its prescaler written before it
  starts. Reading its status word acknowledges the interrupt and re-arms it.
