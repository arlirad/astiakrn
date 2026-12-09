#!/bin/sh
# Compatibility fixture: real mkfs.fat images (FAT32 and FAT16), populated by
# mtools, mounted and written by fat_image_tool, then checked by fsck.fat.
set -eu

tool=$1
work=$2

mkdir -p "$work"

payload=$work/BOOTX64.EFI
long_payload=$work/long-fixture-name.bin

printf 'astia efi payload\n' > "$payload"
printf 'long name payload\n' > "$long_payload"

check_image() {
    image=$1
    bits=$2

    dd if=/dev/zero of="$image" bs=1M count="$3" status=none
    mkfs.fat -F "$bits" -n "ASTIA$bits" "$image" >/dev/null

    mmd -i "$image" ::/EFI ::/EFI/BOOT
    mcopy -i "$image" "$payload" ::/EFI/BOOT/BOOTX64.EFI
    mcopy -i "$image" "$long_payload" "::/EFI/BOOT/long-fixture-name.bin"

    "$tool" "$image" \
        /EFI/BOOT/BOOTX64.EFI "$payload" \
        /EFI/BOOT/long-fixture-name.bin "$long_payload"

    fsck.fat -n "$image"
}

check_image "$work/fat32.img" 32 64
check_image "$work/fat16.img" 16 16
