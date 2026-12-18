#include <astia/common.hpp>

// The bring-up proof image has no heap, but in a generic build it links
// arch_armv7, whose runtime thread contexts come from the heap.  These stubs
// keep the bring-up link self-contained: ready() stays false (so the context
// pool serves early boot) and an allocation attempt yields nullptr.  A
// non-generic build needs none of it and would otherwise get a null-returning
// operator new in place of the real allocator.
#if defined(ASTIA_ARMV7_GENERIC)
namespace astia::mm::heap {
    bool ready() {
        return false;
    }
} // namespace astia::mm::heap

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnew-returns-null"
#pragma clang diagnostic ignored "-Wnonnull"

void* operator new(astia::usz) {
    return nullptr;
}

#pragma clang diagnostic pop
#endif
