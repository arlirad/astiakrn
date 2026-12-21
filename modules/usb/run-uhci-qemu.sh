#!/bin/sh
# Boot the kernel with usb.km against QEMU's piix3 UHCI controller and a
# full-speed keyboard, then require the UHCI bring-up evidence from the
# serial log: controller start, port reset, enumeration, HID class binding,
# and a report delivered through the steady-state interrupt endpoint.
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
log=${ASTIA_USB_LOG:-$artifacts/uhci-qemu.log}
# A unix socket address is limited to 108 bytes and build trees can nest
# deeper than that, so the monitor lives in a short directory.
monitor_dir=${ASTIA_USB_MONITOR_DIR:-/tmp/opencode}
[ -d "$monitor_dir" ] || monitor_dir=${TMPDIR:-/tmp}
monitor=$monitor_dir/astia-uhci-monitor-$$.sock
staging=$artifacts/uhci-initrd
initrd=$artifacts/uhci-initrd.cpio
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
    rm -rf "$staging" "$initrd" "$log" "$monitor"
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

rm -f "$log" "$monitor"
set +e
# piix3 UHCI is the pc machine's default USB controller; the keyboard is a
# full-speed function on port 1.  The monitor injects a held key while the
# guest boots so the interrupt endpoint has a report to deliver.
timeout "${ASTIA_USB_TIMEOUT:-30}" "$qemu" \
    -machine pc -m 128M -kernel "$kernel" \
    -initrd "$initrd" -usb -device usb-kbd \
    -serial "file:$log" -display none \
    -monitor "unix:$monitor,server=on,wait=off" \
    -device isa-debug-exit -no-reboot &
qemu_pid=$!
python3 - "$monitor" <<'PY' &
import socket
import sys
import time

path = sys.argv[1]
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
try:
    while True:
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
set -e

cat "$log"
test "$status" -eq 1
sh "$root/modules/assert-module-load.sh" "$log" mod/usb.km
grep -qF 'usb::uhci: driver probe' "$log"
grep -qF 'usb::uhci: controller ready ports=2' "$log"
grep -qF 'usb::uhci: port 1 enabled speed=full' "$log"
grep -qF 'usb::uhci: device configured interfaces=1' "$log"
grep -qF 'usb::uhci: HID report ' "$log"
grep -qF 'usb::uhci: interrupt polling started' "$log"
grep -qE 'usb::uhci: interrupt report .*keys=4 ' "$log"
grep -qF 'usb::uhci: HID class bound interface=0' "$log"
grep -qF 'usb::uhci: enumeration finished devices=1' "$log"
printf '%s\n' 'QEMU UHCI enumeration, HID binding and interrupt report passed'
