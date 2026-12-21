#include <astia/common.hpp>

#include "board.hpp"
#include "pl011.hpp"

#include <new>

// The bring-up proof image has no heap, but in a generic build it links
// arch_armv7, whose runtime thread contexts come from the heap.  These stubs
// keep the bring-up link self-contained: ready() stays false (so the context
// pool serves early boot) and any allocation attempt halts loudly instead of
// returning null - a throwing new-expression assumes a non-null result, so a
// null return would be silently optimized away at call sites.  The nothrow
// forms return null by definition.  A non-generic build needs none of this.
// If the real heap is ever linked into this target the definitions below
// would clash and must be dropped.
#if defined(ASTIA_ARMV7_GENERIC)
namespace astia::mm::heap {
    bool ready() {
        return false;
    }
} // namespace astia::mm::heap

namespace {
    [[noreturn]] void bringup_heap_halt() {
        astia::plat::armv7_virt::pl011_uart console{astia::plat::armv7_virt::pl011_base};

        console.initialize(static_cast<astia::u32>(astia::plat::armv7_virt::pl011_clock));
        console.write_line(
            "bringup: heap allocation attempted, but this image has no heap");

        while (true) {
            __asm__ volatile("wfi");
        }
    }
} // namespace

void* operator new(astia::usz) {
    bringup_heap_halt();
}

void* operator new[](astia::usz) {
    bringup_heap_halt();
}

void* operator new(astia::usz, std::align_val_t) {
    bringup_heap_halt();
}

void* operator new[](astia::usz, std::align_val_t) {
    bringup_heap_halt();
}

void* operator new(astia::usz, const std::nothrow_t&) noexcept {
    return nullptr;
}

void* operator new[](astia::usz, const std::nothrow_t&) noexcept {
    return nullptr;
}

void* operator new(astia::usz, std::align_val_t, const std::nothrow_t&) noexcept {
    return nullptr;
}

void* operator new[](astia::usz, std::align_val_t, const std::nothrow_t&) noexcept {
    return nullptr;
}
#endif
