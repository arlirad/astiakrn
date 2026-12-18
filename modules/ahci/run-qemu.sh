#!/bin/sh
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
build=${AHCI_BUILD:-$root/build-ahci}
case "$build" in
    /*) ;;
    *) build=$root/$build ;;
esac
artifact_build=${ASTIA_TEST_BUILD:-$build}
image=${AHCI_IMAGE:-$build/fixture.raw}
log=${AHCI_LOG:-$build/ahci-qemu.log}
initrd=${build}/ahci-initrd.cpio
staging=${build}/ahci-initrd
timeout_seconds=${AHCI_TIMEOUT:-40}
qemu=${QEMU:-qemu-system-x86_64}

mkdir -p "$build"
if test ! -f "$image" || test "$(stat -c %s "$image")" -ne 2097152; then
    dd if=/dev/zero of="$image" bs=1M count=2 status=none
    printf 'ASTIA_AHCI_READ\n' | dd of="$image" conv=notrunc status=none
fi

. "$root/modules/kernel-image.sh"
if [ -z "${ASTIA_TEST_BUILD:-}" ]; then
    cmake -S "$root" -B "$build" -DARCH=x86_64 -DPLATFORM=virt -DBOOT=virt \
        -DASTIA_RUNTIME_SKIP_LIFECYCLE=ON
    cmake --build "$build" --target astiakrn_runtime ahci_module
    kernel=$(astia_kernel_image "$build" astiakrn_runtime)
else
    cmake --build "$artifact_build" --target astiakrn_module_runtime ahci_module
    kernel=$(astia_kernel_image "$artifact_build" astiakrn_module_runtime)
fi

rm -rf "$staging"
mkdir -p "$staging/mod" "$staging/tmp" "$staging/dev"
cp "$artifact_build/modules/ahci/ahci.km" "$staging/mod/ahci.km"
(cd "$staging" && find mod tmp dev -print | cpio -o -H newc > "$initrd")

set +e
timeout "$timeout_seconds" "$qemu" \
    -machine q35 -m 128M -kernel "$kernel" \
    -initrd "$initrd" \
    -drive "if=none,format=raw,file=$image,id=ahci0" \
    -device ich9-ahci,id=ahci \
    -device ide-hd,bus=ahci.0,drive=ahci0 \
    -serial "file:$log" -display none -monitor none -device isa-debug-exit -no-reboot
status=$?
set -e

cat "$log"
test "$status" -eq 1
sh "$root/modules/assert-module-load.sh" "$log" mod/ahci.km
grep -qF 'ahci: read selftest ok' "$log"
