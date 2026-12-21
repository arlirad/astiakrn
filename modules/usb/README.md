# USB host stack: xHCI and EHCI

This directory contains a bounded C++ USB host stack and ET_REL host drivers
for xHCI (PCI) and EHCI (Allwinner A10 platform MMIO). `usb_protocol.hpp` owns
the typed host-side USB model: little-endian
descriptor decoding, bounded configuration parsing, HID descriptor validation,
interface and endpoint validation, enumeration state transitions,
generation-checked transfer lifetime, standard setup requests, and a fixed-size
interface driver registry. `hid_keyboard.hpp` selects HID boot keyboard
interfaces, requests boot protocol, decodes eight-byte boot reports, rejects
malformed and rollover reports without inventing key events, and maps usage
and modifier-bit transitions to normalized press/release events for the kernel
input core. The core owns the US layout, lock state, xterm chord encoding and
typematic repeat (`docs/7/input.md`); the USB module registers one input device
for the keyboard and resets it when a report loses synchronization.

`xhci.hpp` exposes setup-packet, TRB, control-ring, interrupt-ring, bulk
endpoint rings, asynchronous cancellation, deferred interrupt, and enumeration
session APIs.
The xHCI module enables bus mastering, allocates page-aligned DMA rings and
contexts, resets a port, enables a slot, performs Address Device and control
transfers, configures a HID interrupt endpoint, requests boot protocol, and
routes decoded input through the kernel's selected `/dev/ttv0` backend. The
interrupt endpoint is serviced by a 1 ms polling timer. Port attach and detach
are interrupt driven: the driver programs the controller's MSI-X vector, enables
interrupter 0, drains completed events into a software queue in the handler, and
wakes the hotplug worker on Port Status Change events. Transfer completions stay
with their existing polling consumers, and a 250 ms port scan remains as a
fallback when MSI-X is unavailable. The serial fallback remains independent.

The parser rejects truncated and zero-length descriptors, invalid standard
lengths, malformed HID descriptors, endpoint zero descriptors, reserved
endpoint bits, invalid transfer attributes, duplicate endpoints, inconsistent
interface endpoint counts, and missing SuperSpeed companion descriptors.
Unknown class and vendor descriptors are retained in the byte stream but
otherwise ignored.

Build the ET_REL object and host tests with CMake. The host test includes a
synthetic xHCI register image and exercises setup, TRB, ring, cancellation,
descriptor, keyboard lifecycle, report, keymap, modifier, and rollover paths.
`usb_keyboard_qemu` builds a GRUB Multiboot2 ISO containing the module and a
`/dev/ttv0` reader, boots it with `qemu-system-x86_64`, waits for
`usb::hid: ready` and `USB_READY`, injects `a`, `b`, `c`, Enter through
QMP, and requires `USB_KEYS:abc` from the reader. It attaches a QEMU
`qemu-xhci` controller and `usb-kbd` device, so it exercises the complete
enumeration → HID boot protocol → interrupt polling → tty path. The
`usb_qemu_keyboard_vga_smoke` target remains a lightweight topology check.

## EHCI (Allwinner A10)

`ehci.hpp` and `ehci.cpp` add an EHCI 1.0 host controller driver for the
Allwinner A10. It owns the asynchronous schedule (control and bulk) and the
periodic schedule (interrupt), performs root-port reset and enumeration with
the `usb_protocol.hpp` parser, and publishes HID functions through the shared
`function_host` interface, so the same HID class driver runs on xHCI and EHCI
hosts. DMA memory comes from `dma_buffer`; on Cortex-A8 the driver cleans the
data cache before the controller reads a descriptor or buffer and invalidates
it before the CPU reads completion status.

`run-ehci-qemu.sh` boots the sun4i kernel on QEMU's `cubieboard` machine with
a high-speed keyboard (control, interrupt and HID class binding) and then with
a mass-storage device (bulk-only INQUIRY). It wraps the kernel as a uImage so
QEMU loads the initrd and passes ATAGS:

```sh
modules/usb/run-ehci-qemu.sh build/sun4i-a10-generic/src/astiakrn \
    build/sun4i-a10-generic/modules/usb/usb.km
```

The A10 CCU gates, USB PHY and VBUS control are not programmed yet; QEMU does
not model them, so they are the next step for the hardware tablet.

## Android USB tethering

The module supports Android's Remote NDIS (RNDIS) and CDC Network Control
Model (NCM) USB networking interfaces. Older Android devices commonly use
RNDIS; recent Pixel phones use NCM. Both paths initialize the phone and carry
ordinary Ethernet II frames over bulk endpoints into the shared `eth` and `ip`
modules.

Enable **Settings → Network & internet → Hotspot & tethering → USB tethering**
on the Pixel. The controller reports port status changes through its event ring,
so the phone may be plugged in before or after boot; attaching it enumerates the
device and registers `eth0`, and unplugging tears the interface down again. If
the MSI-X route cannot be set up, the same worker falls back to a 250 ms port
scan. Load `usb.km`, `eth.km`, `ip.km`, `udp.km`, and `tcp.km` from the initrd.
`netctl link` should then show an interface such as `eth0`.

The development initrd includes `dhcpcd`; configure it for the new interface
after `netctl link` shows it. Modern Pixel builds commonly use a
`10.114.35.0/24` tethering network, while older Android builds commonly use
`192.168.42.0/24`, so DHCP is preferable:

```sh
dhcpcd -1 eth0
```

If DHCP is unavailable, check the phone's tethering subnet and gateway before
using `netctl` to set them manually.
