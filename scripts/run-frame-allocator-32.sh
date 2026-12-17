#!/usr/bin/env bash
# Build and run the 32-bit frame-allocator repro on the host.
#
# It compiles the real kernel/src/mm/frame/allocator.cpp for -m32 against the
# kernel headers and a fake physical arena (a fixed mmap window), then
# exhausts the allocator and fails if any frame outside the managed arena or
# inside the reserved span is handed out.
#
# By default the port's own 8-byte atomic helpers
# (src/arch/i686/support.cpp) are linked, with ASTIA_HOST_TEST making the
# interrupt mask a no-op (the host runs in user mode).  Pass --libatomic to
# link the system libatomic instead as a control: both configurations must
# exhaust the arena without handing out a reserved or repeated frame.
#
# Set ASTIA_ALLOC32_RUNTIME to another port's atomic-helper source to audit
# that port's atomics instead of i686's (for example
# src/arch/ppc/runtime.cpp).
#
# Requirements: clang++ with 32-bit multilib (x86_64 host), no QEMU.
set -Eeuo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
out="${ASTIA_ALLOC32_OUTPUT:-${root}/build/frame_allocator_32_test}"
cxx="${CXX:-clang++}"

runtime=("${ASTIA_ALLOC32_RUNTIME:-${root}/src/arch/i686/support.cpp}")
extra=()
if [[ "${1:-}" == "--libatomic" ]]; then
    runtime=()
    extra=(-latomic)
fi

"$cxx" -m32 -std=c++20 -O1 -g -Wno-atomic-alignment -DASTIA_HOST_TEST \
    -I "${root}/include" \
    "${root}/tests/frame_allocator_32_test.cpp" \
    "${root}/src/mm/frame/allocator.cpp" \
    "${runtime[@]}" "${extra[@]}" \
    -o "$out"

"$out"
