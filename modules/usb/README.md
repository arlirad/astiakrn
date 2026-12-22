# USB host stack: xHCI, EHCI, OHCI and UHCI

This directory contains a bounded C++ USB host stack and ET_REL host drivers
for xHCI (PCI), EHCI (Allwinner A10 platform MMIO), OHCI (Allwinner A10
platform MMIO) and UHCI (x86 PCI I/O ports). `usb_protocol.hpp` owns the typed
host-side USB model:
little-endian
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

## UHCI

`uhci.hpp` carries the UHCI 1.1 wire format: the I/O-port register map, port
status bits, queue-head and transfer-descriptor layouts, and the link, token and
status field helpers. `uhci.cpp` is the PCI function driver. It matches class
0x0c/subclass 0x03/programming interface 0x00 with an I/O BAR, enables I/O
decoding and bus mastering, resets the controller, and builds a 1024-entry
frame list whose chain is interrupt, control, then bulk. Every TD address is a
32-bit DMA address below 4 GiB; x86 is cache-coherent, so publishing a chain
only needs a full fence before the queue element pointer is written.

Transfers share one synchronous engine: a TD chain is published through a
queue head's element pointer and polled until every TD retires. Control
transfers split the data stage into runs of max-sized packets, track the data
toggle per TD, append the zero-length packet a max-sized OUT stage needs, and
give the status stage the opposite direction with DATA1. TD slots rotate
through the pool, and a timed-out transfer is quarantined by stopping the
controller, waiting for it to halt, detaching the queue, and restarting, so no
slot is reused while the controller might still own it. Port reset follows the
USB 2.0 root-port sequence: UHCI has no software port power switch, so the
connection is debounced for 100 ms, the reset signal is driven for 20 ms, the
EOP is allowed to finish, the change bits are cleared, the device gets its
10 ms recovery time, and the port is enabled afterwards.

Enumeration reuses `usb_protocol.hpp` and publishes a boot-keyboard interface as
a `usb_function`, which the shared HID class driver binds through
`function_host`. The interrupt endpoint is the steady-state path: a persistent
interrupt IN TD stays published on the interrupt queue, so the controller
retries a NAK every frame, and a timer callback at the endpoint interval
decodes retired reports through `hid::boot_keyboard` into the input core. The
data toggle follows the USB short-packet rule, and the queue element is
terminated with a read-back handshake before it is republished. A failed
transfer is re-armed with the same toggle (the device never acknowledged the
packet) and the endpoint is only dropped after consecutive errors; a stalled
endpoint is dropped at once, because clearing its halt needs a control
transfer the poll context cannot issue. A HID interface without an
interrupt IN endpoint still binds, through control transfers, but delivers no
key events.

The bulk queue carries mass-storage traffic. Bulk-Only Transport runs the
31-byte CBW, the optional data stage and the 13-byte CSW over the same
endpoints: the data toggle is per endpoint and persists across the phases and
across commands (USB 2.0 §8.6.1), flipping after every successful packet -
short or not - and only a cleared halt re-seeds it. A failed sequence recovers
with the class reset plus endpoint-halt clears.
Bulk packets are submitted one TD at a time because an IN TD's real length
decides the next toggle; a short packet ends the stage. INQUIRY and READ
CAPACITY bring the disk up, and it is registered as a `blkdev` node
(`/dev/usbstor%`) with its partition table published, so READ(10)/WRITE(10)
runs are served through the block layer. On platforms
where a companion EHCI shares the root ports, port ownership (the EHCI `POWNER`
bit) is the EHCI driver's handoff to make before UHCI probes; this module has no
PCI EHCI driver, and the A10 EHCI bindings do not share Intel companion ports.
`run-uhci-qemu.sh` boots the module on QEMU's `piix3-usb-uhci` in two modes: a
full-speed keyboard, where it injects a held key through the monitor and
requires the controller-ready, port-enabled, configured, HID-report,
interrupt-report and class-bound lines; and a USB mass-storage disk, where it
requires the bulk-only inquiry, capacity and block-device registration with the
partition table scanned through READ(10), plus a WRITE(10)/READ(10) round trip
on a scratch sector.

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

The same controller class binds the PCI EHCI function (`ehci-pci`,
programming interface 0x20) as well. Its root ports are shared with the
UHCI/OHCI companions, so each port goes through `port_ownership` in `ehci.hpp`:
an EHCI-owned connected port is reset, a port that did not come up high speed
is handed back by setting `POWNER`, and a companion-owned port is left alone.
A handoff only counts when the `POWNER` read-back confirms it; without a
companion the bit is read-only and the attempt is dropped. The state machine is
host-tested, and the `usb_ehci_qemu_pci` test boots QEMU's q35 EHCI with a
high-speed keyboard.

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

## OHCI (Allwinner A10)

`ohci.hpp` and `ohci.cpp` add an OHCI 1.0 host controller driver for the
Allwinner A10, the full/low-speed companion of the EHCI controllers. It
programs the root hub ports, builds endpoint and transfer descriptor chains
for control, bulk and interrupt transfers, runs the periodic schedule through
the 32-entry HCCA interrupt table, and publishes HID functions through the
shared `function_host` interface. Completion is polled through the done queue
and each descriptor's condition code, and the Cortex-A8 cache maintenance
matches the EHCI driver.

The driver brings up both OHCI controllers. EHCI hands a full/low-speed port
to its companion with `PORTSC.POWNER` (#1188), so OHCI0 serves the first pair
and OHCI1 the second. QEMU's EHCI accepts full-speed devices itself instead of
handing them off, so the QEMU harness uses `usb-ohci-test.km`, a module build
with `ASTIA_USB_OHCI_TEST` that skips the EHCI probe: `run-ohci-qemu.sh`
attaches a full-speed keyboard to the first pair (`usb-bus.0`, OHCI0) and a
mass-storage device to the second (`usb-bus.1`, OHCI1), and requires the same
HID binding, control/interrupt transfers and bulk-only INQUIRY round trip as
the EHCI harness:

```sh
modules/usb/run-ohci-qemu.sh build/sun4i-a10-generic/src/astiakrn \
    build/sun4i-a10-generic/modules/usb/usb.km
```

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
