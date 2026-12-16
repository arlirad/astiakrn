#!/usr/bin/env bash
set -Eeuo pipefail

die() {
    printf 'riscv64 virt kernel smoke: error: %s\n' "$*" >&2
    exit 1
}

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
build="${ASTIA_RISCV64_KERNEL_BUILD:-${root}/build/riscv64-virt}"
qemu="${QEMU:-qemu-system-riscv64}"
readelf="${READELF:-riscv64-linux-gnu-readelf}"
cmake_bin="${CMAKE:-cmake}"
toolchain="${root}/cmake/toolchain-riscv64-virt.cmake"
timeout_seconds="${ASTIA_RISCV64_VIRT_TIMEOUT:-20}"

if ! command -v "$readelf" >/dev/null 2>&1; then
    readelf=readelf
fi

for tool in "$cmake_bin" "$readelf" "$qemu"; do
    command -v "$tool" >/dev/null 2>&1 ||
        die "required tool '$tool' is not available"
done

[[ -f "$toolchain" ]] || die "missing toolchain file: $toolchain"

"$cmake_bin" -S "$root" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DARCH=riscv64 \
    -DPLATFORM=virt \
    -DBOOT=virt \
    -DASTIA_BUILD_TESTS=OFF \
    -DCMAKE_BUILD_TYPE=Debug
"$cmake_bin" --build "$build" --target astia_riscv64_bringup --parallel

image="${build}/src/astia_riscv64_bringup"
[[ -f "$image" ]] || die "build did not produce $image"

header="$("$readelf" -h "$image")"
grep -q 'Class:.*ELF64' <<<"$header" ||
    die "image is not ELF64"
grep -q 'Machine:.*RISC-V' <<<"$header" ||
    die "image is not RISC-V"
grep -q 'Type:.*EXEC' <<<"$header" ||
    die "image is not a static executable"
entry_address="$(awk '/Entry point address:/ { print $4 }' <<<"$header")"
[[ "$entry_address" =~ ^0x[0-9a-fA-F]+$ ]] ||
    die "cannot parse ELF entry point '$entry_address'"
(( entry_address == 0x80200000 )) ||
    die "unexpected ELF entry point $entry_address"

load_addresses="$("$readelf" -lW "$image" | awk '$1 == "LOAD" { print $4 }')"
[[ -n "$load_addresses" ]] || die "image has no LOAD segments"

while IFS= read -r address; do
    [[ "$address" =~ ^0x[0-9a-fA-F]+$ ]] ||
        die "cannot parse LOAD address '$address'"
    (( address >= 0x80200000 )) ||
        die "LOAD segment $address overlaps the OpenSBI firmware area"
done <<<"$load_addresses"

symbol_address() {
    local symbol="$1"
    local value
    value="$("$readelf" -sW "$image" |
        awk -v name="$symbol" '$8 == name { print $2; exit }')"
    [[ "$value" =~ ^[0-9a-fA-F]+$ ]] ||
        die "symbol '$symbol' is missing from $image"
    printf '%s\n' "$value"
}

trap_vector="$(symbol_address __trap_vector)"
(( (0x${trap_vector} & 0x3) == 0 )) ||
    die "trap vector 0x${trap_vector} is not 4-byte aligned"

log="${build}/qemu-smoke.log"
set +e
timeout "$timeout_seconds" "$qemu" \
    -machine virt \
    -bios default \
    -cpu rv64 \
    -m 256M \
    -smp 1 \
    -nographic \
    -kernel "$image" >"$log" 2>&1
status=$?
set -e

if (( status != 0 )); then
    tail -n 40 "$log" >&2 || true
    die "QEMU exited with status $status (expected a clean SRST shutdown)"
fi

require_line() {
    grep -qF "$1" "$log" || {
        tail -n 40 "$log" >&2 || true
        die "missing boot marker: $1"
    }
}

reject_line() {
    if grep -qF "$1" "$log"; then
        tail -n 40 "$log" >&2
        die "unexpected failure marker: $1"
    fi
}

require_line 'ASTIA RISCV VIRT BOOT: EARLY STAGE'
require_line 'fdt: at='
require_line 'console=/soc/serial@10000000'
require_line 'plic: base=0x000000000c000000'
require_line 'ASTIA RISCV VIRT BOOT: SV39 ON'
require_line 'ASTIA RISCV VIRT BOOT: EXCEPTION VECTORS'
require_line 'ASTIA RISCV VIRT BOOT: PLIC READY'
require_line 'ASTIA RISCV VIRT BOOT: TIMER ARMED'
require_line 'timer: delivered=0x0000000000000005'
require_line 'ASTIA RISCV VIRT BOOT: TIMER TICK OK'

reject_line 'fdt: error='
reject_line 'page-map: error'
reject_line 'EXCEPTION HALT'

printf 'riscv64 virt kernel smoke: passed\n'
