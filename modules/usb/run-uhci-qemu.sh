#!/bin/sh
# Boot the kernel with usb.km against QEMU's piix3 UHCI controller and a
# full-speed keyboard, then require the UHCI bring-up evidence from the
# serial log: controller start, port reset, enumeration, HID class binding.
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
staging=$artifacts/uhci-initrd
initrd=$artifacts/uhci-initrd.cpio
qemu=${QEMU:-qemu-system-x86_64}

if ! command -v "$qemu" >/dev/null 2>&1; then
    printf '%s\n' 'qemu-system-x86_64 unavailable; USB host tests remain the smoke test'
    exit 77
fi
if ! command -v cpio >/dev/null 2>&1; then
    printf '%s\n' 'cpio unavailable; USB host tests remain the smoke test'
    exit 77
fi

cleanup() {
    rm -rf "$staging" "$initrd" "$log"
}
trap cleanup EXIT HUP INT TERM

if [ -z "${ASTIA_TEST_BUILD:-}" ]; then
    cmake -S "$root" -B "$build" -DARCH=x86_64 -DPLATFORM=virt -DBOOT=virt \
        -DASTIA_RUNTIME_SKIP_LIFECYCLE=ON
    cmake --build "$build" --target astiakrn_runtime usb_module
    kernel=$(astia_kernel_image "$build" astiakrn_runtime)
else
    cmake --build "$artifact_build" --target astiakrn_module_runtime usb_module
    kernel=$(astia_kernel_image "$artifact_build" astiakrn_module_runtime)
fi

mkdir -p "$staging"
mkdir -p "$staging/mod" "$staging/tmp" "$staging/dev"
cp "${ASTIA_USB_MODULE:-$artifact_build/modules/usb/usb.km}" "$staging/mod/usb.km"
(cd "$staging" && find mod tmp dev -print | cpio -o -H newc > "$initrd")

rm -f "$log"
set +e
# piix3 UHCI is the pc machine's default USB controller; the keyboard is a
# full-speed function on port 1.
timeout "${ASTIA_USB_TIMEOUT:-30}" "$qemu" \
    -machine pc -m 128M -kernel "$kernel" \
    -initrd "$initrd" -usb -device usb-kbd \
    -serial "file:$log" -display none -monitor none \
    -device isa-debug-exit -no-reboot
status=$?
set -e

cat "$log"
test "$status" -eq 1
sh "$root/modules/assert-module-load.sh" "$log" mod/usb.km
grep -qF 'usb::uhci: driver probe' "$log"
grep -qF 'usb::uhci: controller ready ports=2' "$log"
grep -qF 'usb::uhci: port 1 enabled speed=full' "$log"
grep -qF 'usb::uhci: device configured interfaces=1' "$log"
grep -qF 'usb::uhci: HID report ' "$log"
grep -qF 'usb::uhci: HID class bound interface=0' "$log"
grep -qF 'usb::uhci: enumeration finished devices=1' "$log"
printf '%s\n' 'QEMU UHCI enumeration and HID binding evidence passed'
