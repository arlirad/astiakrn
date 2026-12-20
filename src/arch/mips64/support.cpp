// Freestanding runtime support for the MIPS64 stage.
//
// With -ffreestanding the compiler may still emit calls to the standard
// memory routines (struct zero-initialization becomes memset, copies become
// memcpy/memmove).  The kernel's normal libc provides them in the full graph;
// the self-contained bring-up image links this minimal version instead.
#include <astia/common.hpp>

extern "C" {
void* memset(void* destination, int value, astia::usz count) {
    auto* bytes = static_cast<unsigned char*>(destination);

    for (astia::usz index = 0; index < count; ++index) {
        bytes[index] = static_cast<unsigned char>(value);
    }

    return destination;
}

void* memcpy(void* destination, const void* source, astia::usz count) {
    auto*       to   = static_cast<unsigned char*>(destination);
    const auto* from = static_cast<const unsigned char*>(source);

    for (astia::usz index = 0; index < count; ++index) {
        to[index] = from[index];
    }

    return destination;
}

void* memmove(void* destination, const void* source, astia::usz count) {
    auto*       to   = static_cast<unsigned char*>(destination);
    const auto* from = static_cast<const unsigned char*>(source);

    if (to < from) {
        for (astia::usz index = 0; index < count; ++index) {
            to[index] = from[index];
        }
    }
    else if (to > from) {
        for (astia::usz index = count; index > 0; --index) {
            to[index - 1] = from[index - 1];
        }
    }

    return destination;
}

int memcmp(const void* first, const void* second, astia::usz count) {
    const auto* left  = static_cast<const unsigned char*>(first);
    const auto* right = static_cast<const unsigned char*>(second);

    for (astia::usz index = 0; index < count; ++index) {
        if (left[index] != right[index])
            return left[index] < right[index] ? -1 : 1;
    }

    return 0;
}
}

namespace astia::arch::mips {
    // The self-contained bring-up image links no TLB-backed page_map; its
    // refill path is never taken, but the boot exception glue references it.
    __attribute__((weak)) bool handle_tlb_refill(u64, bool) {
        return false;
    }
} // namespace astia::arch::mips
