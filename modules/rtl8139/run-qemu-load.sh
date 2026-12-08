#!/bin/sh
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
build=${RTL8139_BUILD:-$root/build-rtl8139}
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
log=${RTL8139_LOG:-${TMPDIR:-/tmp}/astia-rtl8139-load.log}
qemu=${QEMU:-qemu-system-x86_64}
timeout_seconds=${RTL8139_TIMEOUT:-30}
staging=${artifacts}/rtl8139-initrd
initrd=${artifacts}/rtl8139-initrd.cpio

if [ -z "${ASTIA_TEST_BUILD:-}" ]; then
    cmake -S "$root" -B "$build" -DARCH=x86_64 -DPLATFORM=virt -DBOOT=virt \
        -DASTIA_RUNTIME_SKIP_LIFECYCLE=ON
    cmake --build "$build" --target astiakrn_runtime rtl8139_module
    kernel=$(astia_kernel_image "$build" astiakrn_runtime)
else
    cmake --build "$artifact_build" --target astiakrn_module_runtime rtl8139_module
    kernel=$(astia_kernel_image "$artifact_build" astiakrn_module_runtime)
fi
rm -rf "$staging"
mkdir -p "$staging"
mkdir -p "$staging/mod" "$staging/tmp" "$staging/dev"
cp "$artifact_build/modules/rtl8139/rtl8139.km" "$staging/mod/rtl8139.km"
(cd "$staging" && find mod tmp dev -print | cpio -o -H newc > "$initrd")

set +e
timeout "$timeout_seconds" "$qemu" \
    -machine q35 -m 128M -kernel "$kernel" \
    -initrd "$initrd" -device rtl8139,netdev=rtltest \
    -netdev user,id=rtltest -serial "file:$log" -display none -monitor none \
    -device isa-debug-exit -no-reboot
status=$?
set -e

cat "$log"
test "$status" -eq 1
sh "$root/modules/assert-module-load.sh" "$log" mod/rtl8139.km
grep -qF 'rtl8139: probe ok' "$log"
grep -qF 'rtl8139::selftest: tx selftest ok' "$log"
