#!/usr/bin/env bash
# Build the exec-rollback fixtures: an /sbin/init that execs a dynamic payload
# with a missing PT_INTERP, plus that payload, packed into a cpio initrd.
set -Eeuo pipefail
here="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
clang_bin="${CLANG:-clang}"
"$clang_bin" --target=i686-unknown-elf -m32 -march=i686 -nostdlib -static \
    -Wl,-Ttext=0x08049000 -Wl,--build-id=none \
    -o "$here/exec-init" "$here/exec-init.S"
"$clang_bin" --target=i686-unknown-elf -m32 -march=i686 -nostdlib -static \
    -Wl,-Ttext=0x08049000 -Wl,--build-id=none \
    -o "$here/fp-child" "$here/fp-child.S"
# The bare-metal target links static by default: the linux target is what
# emits a PIE with the (missing) PT_INTERP we want to exercise.
"$clang_bin" --target=i686-linux-gnu -m32 -nostdlib -pie \
    -Wl,--dynamic-linker=/nonexistent-interp.so -Wl,--build-id=none \
    -Wl,-e,_start \
    -o "$here/bad-interp" "$here/bad-interp.S"
rm -rf "$here/root-exec"
mkdir -p "$here/root-exec/sbin" "$here/root-exec/dev" "$here/root-exec/tmp"
cp "$here/exec-init" "$here/root-exec/sbin/init"
cp "$here/bad-interp" "$here/root-exec/sbin/bad-interp"
cp "$here/fp-child" "$here/root-exec/sbin/fp-child"
(cd "$here/root-exec" && find . | cpio -o -H newc --quiet > "$here/initrd-exec.cpio")
printf 'built %s (%s bytes)\n' "$here/initrd-exec.cpio" "$(wc -c < "$here/initrd-exec.cpio")"
