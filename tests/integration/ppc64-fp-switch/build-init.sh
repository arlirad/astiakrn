#!/usr/bin/env bash
# Build the ppc64 cross-switch FP/vector payload and its initrd.
#
# The payload runs as /sbin/init: it pins values in f14/v20, spawns
# /sbin/worker (which pins different values) and blocks in waitpid, then
# checks its own values survived the context switches.
# Exit 0x5a = pass, 0x5b = FP clobbered, 0x5c = vector clobbered,
# 0x61 = spawnve failed, 0x62 = waitpid failed.
#
# Current status (WIP): the boot dies in libc during the spawn path - a user
# DSI in the dynamic-loading window followed by the firmware MCHECK, before
# the checks run (the same MCE signature as the earlier pthread variant,
# which faulted storing at mmap_top + 0x10).  Not wired into the smoke yet.
set -Eeuo pipefail
here="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
port_root="$(cd -- "$here/../../../.." && pwd)"
sysroot="${ASTIA_PPC64_SYSROOT:-$port_root/build/ppc64-sysroot}"
loader="${ASTIA_PPC64_LOADER:-$port_root/build/ppc64-vm-root/lib/ld.astia.so}"
clang_bin="${CLANG:-clang}"
target=powerpc64-unknown-linux-gnu

"$clang_bin" --target=$target -mcpu=power8 -mabi=elfv2 --sysroot="$sysroot" \
    -O1 -fPIE -fno-stack-protector -c "$here/init.c" -o "$here/init.o"
"$clang_bin" --target=$target -mcpu=power8 -mabi=elfv2 --sysroot="$sysroot" \
    -fPIE -pie -nostdlib -fuse-ld=lld -Wl,-e,_start \
    -Wl,--dynamic-linker=/lib/ld.astia.so \
    -o "$here/init" "$here/init.o" "$sysroot/lib/crt0.o" "$sysroot/lib/libc.so"

"$clang_bin" --target=$target -mcpu=power8 -mabi=elfv2 --sysroot="$sysroot" \
    -O1 -fPIE -fno-stack-protector -c "$here/worker.c" -o "$here/worker.o"
"$clang_bin" --target=$target -mcpu=power8 -mabi=elfv2 --sysroot="$sysroot" \
    -fPIE -pie -nostdlib -fuse-ld=lld -Wl,-e,_start \
    -Wl,--dynamic-linker=/lib/ld.astia.so \
    -o "$here/worker" "$here/worker.o" "$sysroot/lib/crt0.o" "$sysroot/lib/libc.so"

rm -rf "$here/root"
mkdir -p "$here/root/sbin" "$here/root/lib" "$here/root/dev" "$here/root/tmp"
cp "$here/init" "$here/root/sbin/init"
cp "$here/worker" "$here/root/sbin/worker"
cp "$loader" "$here/root/lib/ld.astia.so"
cp "$sysroot/lib/libc.so" "$here/root/lib/libc.so"
(cd "$here/root" && find . | cpio -o -H newc --quiet > "$here/initrd.cpio")
printf 'built %s\n' "$here/initrd.cpio"
