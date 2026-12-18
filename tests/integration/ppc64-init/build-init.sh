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

# Negative fixture: a TLS image larger than the 0x7000 thread-pointer bias.
"$clang_bin" --target=powerpc64-unknown-linux-gnu -nostdlib -static \
    -mabi=elfv2 -fuse-ld=lld -Wl,-T,"$here/init.ld" -Wl,--build-id=none \
    -o "$here/init-bigtls" "$here/init-bigtls.S"
rm -rf "$here/root-bigtls"
mkdir -p "$here/root-bigtls/sbin" "$here/root-bigtls/dev" "$here/root-bigtls/tmp"
cp "$here/init-bigtls" "$here/root-bigtls/sbin/init"
(cd "$here/root-bigtls" && find . | cpio -o -H newc --quiet > "$here/initrd-bigtls.cpio")
printf 'built %s (%s bytes)\n' "$here/initrd-bigtls.cpio" \
    "$(wc -c < "$here/initrd-bigtls.cpio")"
