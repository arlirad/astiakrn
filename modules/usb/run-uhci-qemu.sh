#!/bin/sh
# Boot the kernel with usb.km against QEMU's piix3 UHCI controller and require
# the UHCI evidence from the serial log.  Two device kinds share this harness:
#   keyboard (default): a full-speed keyboard; requires bring-up, HID binding
#           and a report delivered through the steady-state interrupt endpoint
#           (the test module keeps the probe alive for one poll window).
#   storage: a USB mass-storage disk with an MBR partition; requires the
#           bulk-only INQUIRY, READ CAPACITY and a block device registered
#           with the partition table scanned through READ(10).
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
build=${ASTIA_USB_BUILD:-$root/build-usb}
case "$build" in
    /*) ;;
    *) build=$root/$build ;;
esac
artifact_build=${ASTIA_TEST_BUILD:-$build}
case "$artifact_build" in
    /*) ;;
    *) artifact_build=$root/$artifact_build ;;
esac
artifacts=${ASTIA_TEST_ARTIFACTS:-$build}
case "$artifacts" in
    /*) ;;
    *) artifacts=$root/$artifacts ;;
esac
. "$root/modules/kernel-image.sh"
kind=${ASTIA_UHCI_TEST:-keyboard}
log=${ASTIA_USB_LOG:-$artifacts/uhci-$kind-qemu.log}
# A unix socket address is limited to 108 bytes and build trees can nest
# deeper than that, so the monitor lives in a short directory.
monitor_dir=${ASTIA_USB_MONITOR_DIR:-${TMPDIR:-/tmp}}
[ -d "$monitor_dir" ] || monitor_dir=/tmp
monitor=$monitor_dir/astia-uhci-monitor-$$.sock
staging=$artifacts/uhci-$kind-initrd
initrd=$artifacts/uhci-$kind-initrd.cpio
disk=$artifacts/uhci-storage.img
disk2=$artifacts/uhci-storage2.img
qemu=${QEMU:-qemu-system-x86_64}
module_target=${ASTIA_USB_MODULE_TARGET:-usb_module}
case "$module_target" in
    usb_uhci_test_module) default_module=$artifact_build/modules/usb/usb-uhci-test.km ;;
    *) default_module=$artifact_build/modules/usb/usb.km ;;
esac
module=${ASTIA_USB_MODULE:-$default_module}

if ! command -v "$qemu" >/dev/null 2>&1; then
    printf '%s\n' 'qemu-system-x86_64 unavailable; USB host tests remain the smoke test'
    exit 77
fi
if ! command -v cpio >/dev/null 2>&1; then
    printf '%s\n' 'cpio unavailable; USB host tests remain the smoke test'
    exit 77
fi
if ! command -v python3 >/dev/null 2>&1; then
    printf '%s\n' 'python3 unavailable; USB host tests remain the smoke test'
    exit 77
fi

cleanup() {
    rm -rf "$staging" "$initrd" "$log" "$monitor" "$disk" "$disk2"
}
trap cleanup EXIT HUP INT TERM

if [ -z "${ASTIA_TEST_BUILD:-}" ]; then
    cmake -S "$root" -B "$build" -DARCH=x86_64 -DPLATFORM=virt -DBOOT=virt \
        -DASTIA_RUNTIME_SKIP_LIFECYCLE=ON
    cmake --build "$build" --target astiakrn_runtime "$module_target"
    kernel=$(astia_kernel_image "$build" astiakrn_runtime)
else
    cmake --build "$artifact_build" --target astiakrn_module_runtime "$module_target"
    kernel=$(astia_kernel_image "$artifact_build" astiakrn_module_runtime)
fi

mkdir -p "$staging"
mkdir -p "$staging/mod" "$staging/tmp" "$staging/dev"
cp "$module" "$staging/mod/usb.km"
(cd "$staging" && find mod tmp dev -print | cpio -o -H newc > "$initrd")

if [ "$kind" = "storage" ]; then
    # A 4 MiB disk with one MBR partition: the partition scan proves the
    # block layer's READ(10) path, not just the bring-up INQUIRY.
    python3 - "$disk" <<'PY'
import struct
import sys

image = bytearray(4 * 1024 * 1024)

image[0:16] = b"ASTIA_USB_STORAGE"
image[446:462] = struct.pack("<B3sB3sII", 0x80, b"\0\0\0", 0x83, b"\0\0\0",
                            2048, 2048)
image[510:512] = b"\x55\xaa"
open(sys.argv[1], "wb").write(image)
PY
    cp "$disk" "$disk2"
fi

rm -f "$log" "$monitor"
set +e
if [ "$kind" = "storage" ]; then
    timeout "${ASTIA_USB_TIMEOUT:-30}" "$qemu" \
        -machine pc -m 128M -kernel "$kernel" \
        -initrd "$initrd" -usb \
        -drive "if=none,id=disk,file=$disk,format=raw" \
        -drive "if=none,id=disk2,file=$disk2,format=raw" \
        -device usb-storage,drive=disk,id=msd \
        -serial "file:$log" -display none \
        -monitor "unix:$monitor,server=on,wait=off" \
        -device isa-debug-exit -no-reboot &
    qemu_pid=$!
    python3 - "$monitor" "$log" <<'PY' &
import socket
import sys
import time

path, log = sys.argv[1], sys.argv[2]
deadline = time.time() + 5
connection = None
while time.time() < deadline:
    try:
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.connect(path)
        break
    except OSError:
        connection = None
        time.sleep(0.01)
if connection is None:
    sys.exit(1)
replugged = False
try:
    while True:
        if not replugged:
            try:
                with open(log, "rb") as stream:
                    registered = stream.read().count(b"block device registered")
            except FileNotFoundError:
                registered = 0
            # Unplug and replug once the first registration is in the log: the
            # hotplug worker runs while the probe's test window is open.
            if registered >= 1:
                connection.sendall(b"device_del msd\n")
                # A drive cannot be reused after device_del, so the replug
                # uses the second pre-created one.
                time.sleep(0.3)
                connection.sendall(
                    b"device_add usb-storage,id=msd2,drive=disk2\n")
                replugged = True
        time.sleep(0.05)
except OSError:
    pass
PY
    injector_pid=$!
    wait "$qemu_pid"
    status=$?
    kill "$injector_pid" 2>/dev/null
    wait "$injector_pid" 2>/dev/null
elif [ "$kind" = "ehci" ]; then
    timeout "${ASTIA_USB_TIMEOUT:-30}" "$qemu" \
        -machine q35 -m 256M -kernel "$kernel" \
        -initrd "$initrd" -usb -device usb-kbd \
        -serial "file:$log" -display none -monitor none \
        -device isa-debug-exit -no-reboot
    status=$?
else
    # piix3 UHCI is the pc machine's default USB controller; the keyboard is a
    # full-speed function on port 1.  The monitor injects a held key while the
    # guest boots so the interrupt endpoint has a report to deliver.
    timeout "${ASTIA_USB_TIMEOUT:-30}" "$qemu" \
        -machine pc -m 128M -kernel "$kernel" \
        -initrd "$initrd" -usb -device usb-kbd,id=kbd \
        -serial "file:$log" -display none \
        -monitor "unix:$monitor,server=on,wait=off" \
        -device isa-debug-exit -no-reboot &
    qemu_pid=$!
    python3 - "$monitor" "$log" <<'PY' &
import socket
import sys
import time

path, log = sys.argv[1], sys.argv[2]
deadline = time.time() + 5
connection = None
while time.time() < deadline:
    try:
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.connect(path)
        break
    except OSError:
        connection = None
        time.sleep(0.01)
if connection is None:
    sys.exit(1)
replugged = False
try:
    while True:
        if not replugged:
            try:
                with open(log, "rb") as stream:
                    bound = stream.read().count(b"HID class bound interface=0")
            except FileNotFoundError:
                bound = 0
            # Unplug and replug once the first bind is in the log: the hotplug
            # worker runs while the probe's test window is open.
            if bound >= 1:
                connection.sendall(b"device_del kbd\n")
                time.sleep(0.3)
                connection.sendall(
                    b"device_add usb-kbd,id=kbd,bus=usb-bus.0,port=1\n")
                replugged = True
        connection.sendall(b"sendkey a 200\n")
        time.sleep(0.05)
except OSError:
    pass
PY
    injector_pid=$!
    wait "$qemu_pid"
    status=$?
    kill "$injector_pid" 2>/dev/null
    wait "$injector_pid" 2>/dev/null
fi
set -e

cat "$log"
test "$status" -eq 1
sh "$root/modules/assert-module-load.sh" "$log" mod/usb.km

if [ "$kind" = "storage" ]; then
    grep -qF 'usb::uhci: driver probe' "$log"
    grep -qF 'usb::uhci: controller ready ports=2' "$log"
    grep -qF 'usb::uhci: port 1 enabled speed=full' "$log"
    grep -qF 'usb::uhci: device configured interfaces=1' "$log"
    grep -qF 'usb::uhci: mass-storage inquiry ' "$log"
    grep -qE 'usb::uhci: mass-storage blocks=[1-9][0-9]* block_bytes=512' "$log"
    grep -qE 'usb::uhci: block device registered /dev/usbstor[0-9]+ partitions=1' "$log"
    grep -qF 'usb::uhci: storage round trip write=1 read=1 same=1' "$log"
    # The monitor unplugs and replugs the disk during the test window, so the
    # block device is torn down and registered again.
    test "$(grep -cF 'usb::uhci: block device registered' "$log")" -ge 2
    grep -qF 'usb::uhci: port 1 detached kind=2' "$log"
    printf '%s\n' 'QEMU UHCI mass-storage inquiry, capacity, block registration, write round trip and replug passed'
elif [ "$kind" = "ehci" ]; then
    grep -qF 'usb::xhci: EHCI PCI driver=0' "$log"
    grep -qF 'usb::ehci: controller ready ports=6' "$log"
    grep -qF 'usb::ehci: HID class bound interface=0' "$log"
    grep -qF 'usb::ehci: enumeration finished devices=1' "$log"
    printf '%s\n' 'QEMU EHCI PCI bring-up and HID binding passed'
else
    grep -qF 'usb::uhci: driver probe' "$log"
    grep -qF 'usb::uhci: controller ready ports=2' "$log"
    grep -qF 'usb::uhci: port 1 enabled speed=full' "$log"
    grep -qF 'usb::uhci: device configured interfaces=1' "$log"
    grep -qF 'usb::uhci: HID report ' "$log"
    grep -qF 'usb::uhci: interrupt polling started' "$log"
    grep -qE 'usb::uhci: interrupt report .*keys=4 ' "$log"
    grep -qF 'usb::uhci: HID class bound interface=0' "$log"
    grep -qF 'usb::uhci: hotplug thread started' "$log"
    # The monitor unplugs and replugs the keyboard during the test window, so
    # the first bind is torn down and a second one follows.
    test "$(grep -cF 'usb::uhci: HID class bound interface=0' "$log")" -ge 2
    grep -qF 'usb::uhci: port 1 detached kind=1' "$log"
    grep -qF 'usb::uhci: enumeration finished devices=1' "$log"
    printf '%s\n' 'QEMU UHCI enumeration, HID binding and interrupt report passed'
fi
