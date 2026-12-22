#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Arlirad
#
# Boot the sun4i kernel on QEMU's cubieboard machine with the USB module in
# the initrd and check the OHCI host controllers against real QEMU USB devices:
#
#   * a full-speed keyboard on the first OHCI controller exercises control,
#     interrupt and HID class-driver binding;
#   * a mass-storage device on the second controller exercises bulk transfers
#     (bulk-only INQUIRY).
#
# The module must be the OHCI harness build (usb-ohci-test.km, compiled with
# ASTIA_USB_OHCI_TEST): QEMU's EHCI accepts full-speed devices itself, so the
# EHCI driver has to stay out of the way to reach the companion controllers.
# The harness covers both OHCI0 (usb-bus.0) and OHCI1 (usb-bus.1).
#
# The kernel is handed to QEMU as a legacy uImage: QEMU's Linux-image path
# loads the initrd and passes ATAGS, while a bare-metal ELF gets neither.
#
# usage: run-ohci-qemu.sh <astiakrn> <usb-ohci-test.km>
# env:   QEMU, OBJCOPY, ASTIA_OHCI_TIMEOUT

set -Eeuo pipefail

QEMU="${QEMU:-qemu-system-arm}"
KERNEL="${1:-${ASTIA_KERNEL:-}}"
MODULE="${2:-${ASTIA_USB_MODULE:-}}"
TIMEOUT="${ASTIA_OHCI_TIMEOUT:-30}"

if [[ -z "$KERNEL" || ! -f "$KERNEL" || -z "$MODULE" || ! -f "$MODULE" ]]; then
    echo "usage: $0 <astiakrn> <usb.km>" >&2
    exit 2
fi

OBJCOPY="${OBJCOPY:-}"
if [[ -z "$OBJCOPY" ]]; then
    for candidate in arm-none-eabi-objcopy llvm-objcopy objcopy; do
        if command -v "$candidate" >/dev/null 2>&1; then
            OBJCOPY="$candidate"
            break
        fi
    done
fi

for tool in "$QEMU" "$OBJCOPY" python3 cpio; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "run-ohci-qemu: required tool unavailable: $tool" >&2
        exit 2
    fi
done

work="$(mktemp -d "${TMPDIR:-/tmp}/astia-ohci.XXXXXX")"
trap 'rm -rf "$work"' EXIT

"$OBJCOPY" -O binary "$KERNEL" "$work/astiakrn.bin"

python3 - "$work/astiakrn.bin" "$work/astiakrn.uImage" <<'PY'
import struct
import sys
import zlib

payload = open(sys.argv[1], "rb").read()


def crc(data):
    return zlib.crc32(data) & 0xFFFFFFFF


# Legacy uImage header: magic, hcrc, time, size, load, entry, dcrc,
# os (Linux), arch (ARM), type (kernel), compression (none), name.
header = struct.pack(
    ">IIIIIII4B32s",
    0x27051956,
    0,
    0,
    len(payload),
    0x40008000,
    0x40008000,
    crc(payload),
    5,
    2,
    2,
    0,
    b"astia kernel",
)
header = header[:4] + struct.pack(">I", crc(header)) + header[8:]

open(sys.argv[2], "wb").write(header + payload)
PY

mkdir -p "$work/initrd/mod" "$work/initrd/dev" "$work/initrd/proc" \
    "$work/initrd/sys" "$work/initrd/tmp" "$work/initrd/run" "$work/initrd/sbin"
cp "$MODULE" "$work/initrd/mod/usb.km"

(cd "$work/initrd" && find . -print0 | cpio --null -o -H newc 2>/dev/null) \
    > "$work/initrd.cpio"

fail() {
    echo "FAIL: $1" >&2
    echo "---- serial log (tail) ----" >&2
    tail -n 60 "$log" >&2
    exit 1
}

# boot_case <name> <extra qemu arguments...>
boot_case() {
    local name="$1"
    local extra=("${@:2}")

    log="$work/${name}.log"

    set +e
    timeout "$TIMEOUT" "$QEMU" \
        -M cubieboard \
        -m 512M \
        -nographic \
        -kernel "$work/astiakrn.uImage" \
        -initrd "$work/initrd.cpio" \
        -nic none \
        -no-reboot "${extra[@]}" > "$log" 2>&1
    set -e
}

# ---- HID keyboard: control + interrupt + class driver on OHCI0 ----
boot_case keyboard -device usb-kbd,bus=usb-bus.0

grep -q 'usb::ohci: OHCI0 controller ready' "$log" ||
    fail "the first OHCI controller did not start"
grep -q 'usb::ohci: OHCI0 enumeration finished devices=1' "$log" ||
    fail "the keyboard was not enumerated on OHCI0"
grep -q 'usb::ohci: device vid=' "$log" ||
    fail "no USB device was enumerated"
grep -q 'usb::ohci: HID class bound' "$log" ||
    fail "the HID class driver did not bind"
grep -q 'usb::ohci: HID report' "$log" ||
    fail "the HID control path did not return a report"
grep -q 'usb::ohci: interrupt report' "$log" ||
    fail "the periodic interrupt transfer did not complete"

echo "PASS: OHCI0 enumerated the QEMU USB keyboard, bound HID and completed"
echo "      control and interrupt transfers"

# ---- Mass storage: bulk transfers on OHCI1 ----
truncate -s 1M "$work/disk.img"

boot_case storage \
    -drive if=none,id=ohci-disk,file="$work/disk.img",format=raw \
    -device usb-storage,drive=ohci-disk,bus=usb-bus.1

grep -q 'usb::ohci: OHCI1 controller ready' "$log" ||
    fail "the second OHCI controller did not start"
grep -q 'usb::ohci: OHCI1 enumeration finished devices=1' "$log" ||
    fail "the storage device was not enumerated on OHCI1"
grep -q 'usb::ohci: mass-storage bulk path ok' "$log" ||
    fail "the bulk-only INQUIRY did not complete"

echo "PASS: OHCI completed the mass-storage bulk round trip"

grep -hE 'usb::ohci: (controller|port [0-9]+ enabled|device|HID|interrupt|bulk|mass|enumeration)' \
    "$work"/*.log | sed -E 's/^\[[^]]*\] //' || true
