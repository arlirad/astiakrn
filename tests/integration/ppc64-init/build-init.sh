#!/usr/bin/env bash
# Build the minimal ppc64 /sbin/init and the cpio initrd for the M2 smoke.
set -Eeuo pipefail
here="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
clang_bin="${CLANG:-clang}"
"$clang_bin" --target=powerpc64-unknown-linux-gnu -nostdlib -static \
    -mabi=elfv2 -fuse-ld=lld -Wl,-T,"$here/init.ld" -Wl,--build-id=none \
    -o "$here/init" "$here/init.S"
rm -rf "$here/root"
mkdir -p "$here/root/sbin" "$here/root/dev" "$here/root/tmp"
cp "$here/init" "$here/root/sbin/init"
(cd "$here/root" && find . | cpio -o -H newc --quiet > "$here/initrd.cpio")
printf 'built %s (%s bytes)\n' "$here/initrd.cpio" "$(wc -c < "$here/initrd.cpio")"
