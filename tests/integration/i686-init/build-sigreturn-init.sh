#!/usr/bin/env bash
# Build the ring-3 signal-frame i686 /sbin/init and its cpio initrd.
set -Eeuo pipefail
here="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
clang_bin="${CLANG:-clang}"
"$clang_bin" --target=i686-unknown-elf -m32 -march=i686 -nostdlib -static \
    -Wl,-Ttext=0x08049000 -Wl,--build-id=none \
    -o "$here/sigreturn-init" "$here/sigreturn-init.S"
rm -rf "$here/root-sigreturn"
mkdir -p "$here/root-sigreturn/sbin" "$here/root-sigreturn/dev" \
    "$here/root-sigreturn/tmp"
cp "$here/sigreturn-init" "$here/root-sigreturn/sbin/init"
(cd "$here/root-sigreturn" && find . | cpio -o -H newc --quiet \
    > "$here/initrd-sigreturn.cpio")
printf 'built %s (%s bytes)\n' "$here/initrd-sigreturn.cpio" \
    "$(wc -c < "$here/initrd-sigreturn.cpio")"
