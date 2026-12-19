#!/usr/bin/env bash
# The riscv32 rtl8139 driver must program RBSTART (0x30) and RCR (0x44) with
# one wide store each.  x86 tolerates unaligned accesses, so only the riscv32
# codegen proves the endian/regs volatile path stays wide; a byte-split store
# would silently work on x86 and fail on this port.
set -Eeuo pipefail

image="$1"
disassembly=$(llvm-objdump -d \
    --disassemble-symbols=_ZN7rtl813918configure_hardwareEv "$image")

printf '%s\n' "$disassembly"

if [[ -z "$(printf '%s\n' "$disassembly" | grep -E '^[[:space:]]+[0-9a-f]+:')" ]]; then
    printf 'configure_hardware not found in %s\n' "$image" >&2
    exit 1
fi

for offset in 0x30 0x44; do
    if ! printf '%s\n' "$disassembly" | grep -Eq "sw[[:space:]]+[a-z0-9]+, ${offset}\\("; then
        printf 'no wide store to %s in configure_hardware\n' "$offset" >&2
        exit 1
    fi
done

if printf '%s\n' "$disassembly" |
    grep -Eq "sb[[:space:]]+[a-z0-9]+, 0x(3[0-3]|4[4-7])\\("; then
    printf 'MMIO store split into byte accesses in configure_hardware\n' >&2
    exit 1
fi

printf 'rtl8139 MMIO stores are wide\n'
