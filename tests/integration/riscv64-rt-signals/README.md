# riscv64 RT-signals VM fixture

Syscall-level test of the realtime-signal ABI (`sigqueue` payload,
`sigtimedwait` priority order, `-EAGAIN` on a full queue), run as `/sbin/init`
in the riscv64 QEMU `virt` VM.

The payload speaks raw syscalls only and links no libc, so the
`astia_sigset_t`/`astia_siginfo_t` widths come from the kernel headers it is
compiled against (pinned additionally by `_Static_assert`s in `rt-signals.c`).

## Building

```
tests/integration/riscv64-rt-signals/build-init.sh
```

produces `initrd.cpio` with the payload as `/sbin/init`.

## Running

The fixture needs a kernel with the realtime-signal ABI (merged as #1261,
in `main` since #1284).  Boot it in QEMU with the fixture initrd:

  ```
  qemu-system-riscv64 -machine virt -bios default -m 256M -smp 1 -nographic \
      -initrd tests/integration/riscv64-rt-signals/initrd.cpio \
      -kernel <build>/src/astiakrn
  ```

The fixture itself links no libc and speaks the ABI through raw syscalls; a
libc-linked userspace booted beside this kernel must be built against libc
headers that mirror the RT ABI (astialibc#198).

## Result

The ABI has no synchronous write syscall, so the fixture reports through its
exit status, printed by the kernel reap line
`init exited pid=1 status=<n>`: `0x50 | bits`, where bit 0 is the `si_value`
round trip, bit 1 the priority/FIFO order and bit 2 the `EAGAIN` plus drain
check. All checks passing is status `0x57` (`status=22272` in the log).
