#!/bin/sh
# Boot the Astia UKI stub under OVMF in QEMU and assert its banner.
#
# Firmware loads /EFI/BOOT/BOOTX64.EFI from a small FAT image, so this works
# without the kernel, GRUB or a disk image.  The stub writes to COM1 directly,
# which keeps the check independent of the firmware console configuration.
set -eu

efi=${1:-}
if [ -z "$efi" ] || [ ! -f "$efi" ]; then
    echo "usage: run-qemu.sh <stub.efi>" >&2
    exit 2
fi

work=${ASTIA_UKI_RUN:-/tmp/astia-uki-run}
qemu=${QEMU:-qemu-system-x86_64}
ovmf_code=${OVMF_CODE:-/usr/share/ovmf/x64/OVMF_CODE.4m.fd}
ovmf_vars=${OVMF_VARS:-/usr/share/ovmf/x64/OVMF_VARS.4m.fd}
marker=${ASTIA_UKI_MARKER:-Astia UKI: EFI application entered}
timeout_seconds=${ASTIA_UKI_TIMEOUT:-30}

command -v mformat >/dev/null 2>&1 || {
    echo "mformat (mtools) is required" >&2
    exit 2
}
command -v mmd >/dev/null 2>&1 || {
    echo "mmd (mtools) is required" >&2
    exit 2
}
command -v mcopy >/dev/null 2>&1 || {
    echo "mcopy (mtools) is required" >&2
    exit 2
}
[ -f "$ovmf_code" ] || {
    echo "OVMF code not found: $ovmf_code" >&2
    exit 2
}
[ -f "$ovmf_vars" ] || {
    echo "OVMF vars not found: $ovmf_vars" >&2
    exit 2
}

rm -rf "$work"
mkdir -p "$work"
cp "$ovmf_vars" "$work/OVMF_VARS.fd"
truncate -s 16M "$work/esp.img"
mformat -i "$work/esp.img" -m 0xf8 ::
mmd -i "$work/esp.img" ::/EFI ::/EFI/BOOT
mcopy -i "$work/esp.img" "$efi" ::/EFI/BOOT/BOOTX64.EFI

status=0
timeout "$timeout_seconds" "$qemu" \
    -machine q35 -m 256 -display none -no-reboot -net none \
    -drive if=pflash,format=raw,readonly=on,file="$ovmf_code" \
    -drive if=pflash,format=raw,file="$work/OVMF_VARS.fd" \
    -drive if=virtio,format=raw,file="$work/esp.img" \
    -serial "file:$work/serial.log" || status=$?

if grep -qF "$marker" "$work/serial.log" 2>/dev/null; then
    echo "UKI stub boot: PASS"
    exit 0
fi

echo "UKI stub boot: FAIL (qemu status $status, marker not seen)" >&2
tail -20 "$work/serial.log" 2>/dev/null >&2 || true
exit 1
