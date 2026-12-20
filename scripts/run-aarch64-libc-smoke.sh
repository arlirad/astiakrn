#!/usr/bin/env bash
# Boot the generic AArch64 kernel into the real Astia libc: build the sibling
# libc for aarch64-unknown-elf, link a tiny stdio-free program, and require its
# write(1, ...) output plus exit status on the serial line.
set -Eeuo pipefail

die() {
    printf 'aarch64 libc smoke: error: %s\n' "$*" >&2
    exit 1
}

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${root}/scripts/port-qemu.sh"
port_qemu_load aarch64-virt || {
    echo "no QEMU recipe for aarch64-virt" >&2
    exit 2
}
if [ -n "${ASTIA_LIBC_DIR:-}" ]; then
    libc=$ASTIA_LIBC_DIR
elif [ -f "$root/../libc/sources.cmake" ]; then
    libc=$root/../libc
else
    libc=$root/../../libc
fi
kernel_build="${ASTIA_AARCH64_GENERIC_BUILD:-${root}/build/aarch64-generic}"
libc_build="${ASTIA_AARCH64_LIBC_BUILD:-${root}/build/aarch64-libc}"
qemu="${QEMU:-$PORT_QEMU}"
cmake_bin="${CMAKE:-cmake}"
cross_cc="${AARCH64_CC:-aarch64-linux-gnu-gcc}"
cross_gcc="${AARCH64_GCC:-aarch64-linux-gnu-gcc}"
dtc_bin="${DTC:-dtc}"
timeout_seconds="${ASTIA_AARCH64_LIBC_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
initrd_address=0x48000000

[[ -f "$libc/sources.cmake" ]] || die "sibling libc not found at $libc"
for tool in "$cmake_bin" "$qemu" "$cross_cc" "$cross_gcc" "$dtc_bin" cpio; do
    command -v "$tool" >/dev/null 2>&1 ||
        die "required tool '$tool' is not available"
done

"$cmake_bin" -S "$root" -B "$kernel_build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$root/cmake/toolchain-aarch64-virt.cmake" \
    -DARCH=aarch64 -DPLATFORM=virt -DBOOT=virt \
    -DASTIA_AARCH64_GENERIC=ON -DASTIA_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Debug
"$cmake_bin" --build "$kernel_build" --target astiakrn --parallel

"$cmake_bin" -S "$libc" -B "$libc_build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$libc/cmake/astia-aarch64-clang.cmake" \
    -DASTIA_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Release
"$cmake_bin" --build "$libc_build" --parallel

kernel="$kernel_build/src/astiakrn"
archive="$libc_build/libastia_libc.a"
[[ -f "$kernel" && -f "$archive" ]] || die "kernel or libc archive missing"

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

mkdir -p "$work/root/sbin" "$work/root/dev" "$work/root/tmp"
cat >"$work/hello.c" <<'EOF'
#include <unistd.h>

int main(void) {
    const char message[] = "hello from astia aarch64 userspace\n";

    write(1, message, sizeof message - 1);

    return 42;
}
EOF

resource_dir="$(clang -print-resource-dir)"
compile=(--target=aarch64-unknown-elf -ffreestanding -fno-builtin -fno-pic
         -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables
         -mno-outline-atomics -nostdinc -isystem "$resource_dir/include"
         -I"$libc/include" -I"$libc/src")

clang "${compile[@]}" -O2 -c "$work/hello.c" -o "$work/hello.o"
clang "${compile[@]}" -c "$libc/src/arch/aarch64/crt0.S" -o "$work/crt0.o"
"$cross_cc" -nostdlib -static -Wl,-Ttext-segment=0x50000000 \
    -o "$work/root/sbin/init" "$work/crt0.o" "$work/hello.o" "$archive" -lgcc

(
    cd "$work/root"
    find . -print | cpio -o --format=newc --quiet >"$work/initrd.cpio"
)

initrd_size="$(wc -c <"$work/initrd.cpio")"
initrd_end="$(printf '0x%x' $((initrd_address + initrd_size)))"

"$qemu" \
    $PORT_QEMU_MACHINE,dumpdtb=$work/base.dtb \
    -cpu cortex-a57 -m "$PORT_QEMU_MEMORY" -smp 1 -display none -monitor none -nic none
"$dtc_bin" -I dtb -O dts -o "$work/base.dts" "$work/base.dtb" 2>/dev/null

python3 - "$work/base.dts" "$initrd_address" "$initrd_end" <<'PY'
import sys
from pathlib import Path

path, start, end = sys.argv[1], sys.argv[2], sys.argv[3]
text = Path(path).read_text()
at = text.find("chosen {")
if at < 0:
    raise SystemExit("QEMU DTB has no /chosen node")
at = text.find("\n", at) + 1
props = (
    f"\t\tlinux,initrd-start = <0x0 {start}>;\n"
    f"\t\tlinux,initrd-end = <0x0 {end}>;\n"
)
Path(path).write_text(text[:at] + props + text[at:])
PY
"$dtc_bin" -I dts -O dtb -o "$work/initrd.dtb" "$work/base.dts" >/dev/null 2>&1

timeout "$timeout_seconds" "$qemu" \
    $PORT_QEMU_MACHINE \
    -cpu cortex-a57 -m "$PORT_QEMU_MEMORY" -smp 1 \
    -display none -monitor none -serial "file:$work/serial.log" \
    -no-reboot -nic none \
    -kernel "$kernel" \
    -dtb "$work/initrd.dtb" \
    -device "loader,file=$work/initrd.cpio,addr=$initrd_address,force-raw=on" \
    >/dev/null 2>&1 || true

grep -q 'hello from astia aarch64 userspace' "$work/serial.log" || {
    tail -40 "$work/serial.log" >&2
    die "libc write(1) did not reach the console"
}
grep -q 'init exited pid=1 status=10752' "$work/serial.log" || {
    tail -40 "$work/serial.log" >&2
    die "libc main did not exit with status 42"
}

printf 'aarch64 libc smoke: ok\n'
