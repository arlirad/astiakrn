# PS/2 input module

This module owns both 8042 ports: the keyboard port decodes untranslated
set-2 scan codes, the auxiliary port assembles PS/2 mouse packets, and both
submit through `astia::input::submit()` as the input core's device-neutral key
and pointer events. The kernel input core owns the US layout, modifier and
lock state, typematic repeat and the tty sink into ttv0; pointer samples go to
the `/dev/input0` event stream and never reach the terminal.

It is loaded as an ET_REL member of the boot initrd. There is no kernel init
step and no `hw::drivers` or filesystem registration for this device.

## Lifetime

The module is deliberately boot-lifetime resident and non-unloadable, and the
kernel owns the lifetime reference:

- `module_main` completes controller/keyboard/mouse bring-up, then claims
  `astia::dev::irq_route` lines 1 (keyboard) and, when the mouse is live, 12
  (auxiliary). The kernel resolves the calling module, takes an active
  reference on it, and binds guarded IRQ routes whose enter/leave callbacks
  acquire and release that reference.
- The module then calls `astia::module::make_resident()`, which resolves the
  caller and marks it permanently non-unloadable. A subsequent `request_exit()`
  returns the resident result, keeps the image mapped, and skips fini/unmap.
- If a claim fails, no reference or handler is retained. If bring-up fails
  after a claim, the routes are released (masking the lines and dropping the
  kernel references) and the image is left clean.
- All controller, decoder and packet state is `static constinit`, as is the
  input device handle, and it lives for the system lifetime.

The module never releases the routes because both IRQ lines remain registered
for the system lifetime. Close waiters that become ready in interrupt context
are parked and delivered by the kernel's normal-context pump, never inline.

Module images are reached through the kernel direct map
(`kernel_base + physical`), which is shared into process address spaces. That
is required here because IRQ1/IRQ12 can arrive while a userspace process has
its address space active.

## Hardware contract

- Controller translation is disabled on both ports.
- Both interfaces are disabled (`AD`, `A7`) before the command byte is
  captured, the captured value is cross-checked after `A7`, and the
  controller self-test (`AA -> 55`) plus first-port test (`AB -> 00`) run with
  both ports inhibited.
- The auxiliary port test (`A9`) decides whether the second port is usable.
  A zero reply enables the auxiliary clock and sets up IRQ12; any other reply
  (including the `FF` many controllers return with no device) leaves the port
  disabled exactly as before, so a keyboard-only machine never has an
  unread auxiliary byte holding the shared output buffer.
- The final command byte keeps translation and both IRQ bits clear until
  `enable_interrupt()`, which sets IRQ1 and (when the mouse is live) IRQ12.
  The 8259 cascade input for slave IRQs is opened by the PIC's `unmask()`.
- Config replies are accepted only when the reserved bits are clear and the
  inhibited ports report disabled, so an in-flight device byte is drained,
  never stored as the command byte. A self-test that resets the command byte
  is followed by reinstating and verifying the inhibited configuration.
- The keyboard is reset, selects scan-code set 2, and is explicitly enabled
  for scanning with `F4`. The mouse is reset, put in its default state
  (`F6`), and probed for the IntelliMouse extension with the sample-rate
  sequence `200, 100, 80`; when `F2` then reports id 3 the driver assembles
  4-byte packets (wheel and two extra buttons), otherwise it stays on the
  3-byte protocol. An Explorer-class id 4 device is reset back to the plain
  3-byte protocol instead of desynchronizing the parser. Data reporting is
  enabled last (`F4`).
- Keyboard and mouse commands share the bounded ACK/RESEND policy. The
  controller's `D4` prefix routes each mouse command byte to the auxiliary
  input buffer, and `D3`/`D2` remain test-only output injection paths.
- The ISR drains a bounded number of output-buffer bytes. Each driver reads
  only its own port: an auxiliary byte at the front is left for the mouse and a
  keyboard byte is left for the keyboard, so neither can steal the other's
  data. Parity/timeout bytes and ACK/RESEND/BAT protocol bytes are consumed
  and never reach a decoder.
- `enable_interrupt` flushes any byte that arrived while the IRQs were masked
  after writing the IRQ-enable configuration, so a stale output byte cannot
  hold the controller once the lines are unmasked.
- If the mouse cannot be initialized, the module disables the auxiliary
  interface again and keeps the keyboard working. If IRQ12 cannot be claimed
  or unmasked, the same fallback applies: no enabled auxiliary port without a
  reader.
- No unrestricted `pio_bus` or `device_pio` is exposed. The module asks for
  its own `0x60`/`0x64` range with `astia::dev::claim_io_window()` and passes
  the granted window to the controller; the window rejects ports outside it.

## Input scope

The keyboard decoder covers set-2 make/break, `E0`/`E1` prefixes, Pause,
PrintScreen, fake shifts and error recovery, and maps them onto the input
core's logical key IDs (`astia::input::key`). Modifiers are reported as
ordinary press/release events, left and right distinct; caps lock is reported
as a lock key and toggled by the core.

The mouse parser accepts a packet only when its first byte has the always-set
bit 3, so a mid-packet desync drops the partial packet instead of misreading
it. It extracts the button bits, the 9-bit signed X/Y deltas with overflow
saturation, and (4-byte mode) the wheel and fourth/fifth buttons. Y is
normalized to screen orientation (positive down), matching the pointer event
vocabulary in `include/astia/input/event.hpp`.

The module emits events only. Layout, caps/num lock interpretation, keypad
overlay, terminal control bytes, navigation and function-key sequences, xterm
modifier chords and typematic repeat all belong to the input core. Dead keys,
international layouts and media keys are out of scope for this slice.

## Tests

Host units cover the fake 8042 controller ordering/configuration/self-test,
ACK/RESEND/BAT ordering and bounds, protocol-response separation, guarded
port windows, per-port reads, aux command routing, set-2 decoding, normalized
event emission and error recovery, plus the mouse packet parser (3- and
4-byte packets, sign extension, wheel, extra buttons, overflow saturation and
out-of-sync bytes). Keymap and repeat behavior is covered by the kernel input
tests. `tests/check-imports.sh` validates that the module imports only the
approved public platform, input and log symbols.

`astia_ps2_qemu` builds a GRUB Multiboot2 ISO with the module and a ttv0/input
reader in the initrd, boots it with `qemu-system-x86_64`, waits for the
module-ready and probe markers, injects `a`, `b`, `c`, Enter through QMP,
then injects relative mouse motion and a left-button press/release through the
human monitor. It requires `PS2_KEYS:abc`, the key records from
`/dev/input0`, the pointer records and `PS2_POINTER_DONE`. No USB keyboard is
attached.

```sh
cmake -S . -B build -G Ninja -DARCH=x86_64 -DPLATFORM=virt -DBOOT=virt
cmake --build build --parallel
ctest --test-dir build -L ps2 --output-on-failure
```
