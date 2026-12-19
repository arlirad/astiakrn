#!/usr/bin/env bash
# The riscv32 rtl8139 driver must program RBSTART (0x30) and RCR (0x44) with
# one wide store each.  x86 tolerates unaligned accesses, so only the riscv32
# codegen proves the endian/regs volatile path stays wide; a byte-split store
# would silently work on x86 and fail on this port.
#
# configure_hardware is disassembled by its mangled symbol name on purpose:
# if the MMIO stores move into a helper, this check fails loudly instead of
# silently passing on an empty disassembly.
set -Eeuo pipefail

image="$1"
disassembly=$(llvm-objdump -d \
    --disassemble-symbols=_ZN7rtl813918configure_hardwareEv "$image")

printf '%s\n' "$disassembly"

if [[ -z "$(printf '%s\n' "$disassembly" | grep -E '^[[:space:]]+[0-9a-f]+:')" ]]; then
    printf 'configure_hardware not found in %s\n' "$image" >&2
    exit 1
fi

# Exactly one access to each register word, and it must be a wide store: a
# byte/half split or any read of the same word fails the check.
for offset in 0x30 0x44; do
    case "$offset" in
        0x30) pattern='0x3[0-3]' ;;
        0x44) pattern='0x4[4-7]' ;;
    esac

    accesses=$(printf '%s\n' "$disassembly" | grep -E ", ${pattern}\\(" || true)
    total=$(printf '%s\n' "$accesses" | grep -c . || true)
    # The mnemonic is anchored with surrounding whitespace so fsw/c.sw do not
    # match, and the offset must be exactly the register's first byte - a
    # misaligned in-range store is not a wide access to the register.
    wide=$(printf '%s\n' "$accesses" |
        grep -cE "[[:space:]]sw[[:space:]]+[a-z0-9]+, ${offset}\\(" || true)

    if [[ "$total" -ne 1 || "$wide" -ne 1 ]]; then
        printf 'expected exactly one wide store to %s, found %s accesses (%s wide)\n' \
            "$offset" "$total" "$wide" >&2
        exit 1
    fi
done

printf 'rtl8139 MMIO stores are wide\n'
