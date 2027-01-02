# PSP (Allegrex) port

`ARCH=mips PLATFORM=psp BOOT=psp` targets the Sony PSP-1000 (01g): an
Allegrex CPU (little-endian, MIPS II base), 32 MiB of RAM at physical
`0x08000000`, and no TLB. Tracking issue: #485.

What exists today is the bring-up image, `astia_psp_bringup`. It puts a text
console on the framebuffer and on Uart4, takes five system timer interrupts
through the interrupt controller, and checks a syscall round trip. The
generic kernel graph (`ASTIA_MIPS_GENERIC`) isn't wired for PSP yet.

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
```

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
  8 MiB of RAM.

Nothing here has run on a real PSP yet.

## Allegrex details the code depends on

- One exception vector at EBase, which is CP0 register 25. There's no
  +0x180 general vector.
- `mfc0`/`mtc0` have no `sel` field.
- For `syscall`, EPC points at the instruction, and CP0 register 21 holds the
  code shifted left by 2 (checked in jpcsp by the bring-up probe).
- System timer 0 (`0xBC500000`, IRQ 15) needs its prescaler written before it
  starts. Reading its status word acknowledges the interrupt and re-arms it.
