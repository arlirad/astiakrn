# M2b next step: `ra=9` on the AIO submit path

State: branch `mips-userspace`, base `795510a0`. Init runs in user mode on
`-cpu P5600`; the first `getpid` round-trips. The terminal fault is an AdEL at
user `0x40013db8` (`jr $ra` in `__astia_raw6`) with `BadVAddr = 9` after
`io_submit` (`v0 = 2`).

Known evidence:

- At syscall entry the saved `frame->ra` is correct (`0x400153d0`).
- No `DXY` marker is printed for `io_submit`, so the corruption happens inside
  the handler or a context switch it performs, before the return image is
  written back.
- `user_image` in `src/arch/mips/port.cpp` and `syscall_return::layout` in
  `include/arch/mips/astia/arch/syscall_image.hpp` are field-for-field
  identical (25 x u64: mode, v0, v1, a0-a3, arg4, arg5, epc, status, sp,
  s0-s7, fp, ra, gp, hi, lo).
- `$9` is `t1` in O32, not `a5`; arg 5/6 are stack slots at `sp+16/20`.
- `$at` is saved/restored by `exception.S`; `$gp` is not saved at all
  (astiakrn#349).

## Exact next step

1. In `kernel/src/boot/malta/arch/mips/generic_boot.cpp`, in the syscall branch:
   - after `syscall_entry_capture(...)`, print the `ra` field of the image
     (add a small debug accessor to `syscall_return` or reinterpret the
     overlay in the boot TU);
   - before `syscall_entry_return(...)`, print the local `ra` value;
   - after it, print `frame->ra` and the frame words at offsets `0x60` (t9),
     `0x64` (lo), `0x68` (hi), `0x6c` (ra), `0x70` (fp), `0x74` (sp).
   Compare all of them with the entry value `0x400153d0`.
2. Rebuild and run the P5600 init smoke:

       cmake --build kernel/build/mips-generic --target astiakrn --parallel
       timeout 30 qemu-system-mips -M malta -cpu P5600 -m 256M \
           -display none -monitor none -serial null -serial null \
           -serial stdio -no-reboot \
           -kernel kernel/build/mips-generic/src/astiakrn \
           -initrd /home/tymk/Projects/_prg/embedded/osdev/astia/.cache/mips-userspace/initrd.cpio.zst

3. If `in.ra` is already `9` after capture, the write into the image is
   wrong; if it is correct but `frame->ra` becomes `9`, look for a second
   writer to the frame slot (nested exception, AIO submit context switch, or
   a u32/u64 big-endian half store such as the earlier `context` bug).
4. While there: add `hi`/`lo` to capture/return. `gp` needs the frame slot
   from astiakrn#349 first.

Working reference: aarch64 `context_prepare_fork`/syscall entry; riscv64 has a
fork implementation on `riscv64-signal-context` @ `d9a779d6`.

## Resolution

The instrumentation above showed the `ra` slot is never corrupted: the image
after capture, the local before return, and `frame->ra` after return all stay
`0x400153d0`. The terminal AdEL is a *nested* exception: it is taken with
EXL=1, so EPC keeps the user syscall EPC (`0x40013db8`, which reads as
`jr $ra`) and `BadVAddr=9` is the kernel's fault address, not a user `ra`.

The actual fault is exception-stack exhaustion. Every user exception ran on
the single 16 KiB `__exception_stack`. Painting the free part of that stack
before the `io_submit` dispatch and scanning it afterwards showed the syscall
call chain reaching the stack bottom (`MIPS STACK LOW` ==
`__exception_stack`) and beyond, into the `.bss` directly below it (process
registry buckets, futex waiter entries). A later `scheduler::tick` then
dereferenced a `shptr` whose control block had been overwritten by stack
data; the bogus value varies with layout (`0x9`, `0x8807027e`, ...).

Fix: user-mode exceptions now run on the current thread's 64 KiB kernel stack
(`astia_mips_kernel_stack_top`, published by `cpu::set_kernel_stack`); the
dedicated exception stack remains the early-boot fallback. Nested exceptions
still keep the interrupted `$sp`. `hi`/`lo` are also captured and restored in
the syscall image; `gp` still needs its exception-frame slot (astiakrn#349).
