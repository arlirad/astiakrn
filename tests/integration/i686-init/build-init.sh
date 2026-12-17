#!/usr/bin/env bash
# Build the minimal i686 /sbin/init and the cpio initrd for the fault smoke.
set -Eeuo pipefail
here="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
clang_bin="${CLANG:-clang}"
"$clang_bin" --target=i686-unknown-elf -m32 -march=i686 -nostdlib -static \
    -Wl,-Ttext=0x08049000 -Wl,--build-id=none \
    -o "$here/init" "$here/init.S"
rm -rf "$here/root"
mkdir -p "$here/root/sbin" "$here/root/dev" "$here/root/tmp"
cp "$here/init" "$here/root/sbin/init"
(cd "$here/root" && find . | cpio -o -H newc --quiet > "$here/initrd.cpio")
printf 'built %s (%s bytes)\n' "$here/initrd.cpio" "$(wc -c < "$here/initrd.cpio")"
