// Freestanding runtime support for the i686 stage.
//
// With -ffreestanding the compiler may still emit calls to the standard
// memory routines (struct zero-initialization becomes memset, copies become
// memcpy/memmove).  The kernel's normal libc provides them in the full
// graph; the self-contained bring-up image links this minimal version
// instead, exactly as the other 32-bit port does.
//
// The definitions are weak: the generic kernel graph links libcore's strong
// ones, while the bring-up image (no libc) resolves to these.

#include <astia/common.hpp>

extern "C" {
__attribute__((weak)) void* memset(void* destination, int value, astia::usz count) {
    auto* bytes = static_cast<unsigned char*>(destination);

    for (astia::usz index = 0; index < count; ++index) {
        bytes[index] = static_cast<unsigned char>(value);
    }

    return destination;
}

__attribute__((weak)) void* memcpy(void* destination, const void* source, astia::usz count) {
    auto*       to   = static_cast<unsigned char*>(destination);
    const auto* from = static_cast<const unsigned char*>(source);

    for (astia::usz index = 0; index < count; ++index) {
        to[index] = from[index];
    }

    return destination;
}

__attribute__((weak)) void* memmove(void* destination, const void* source, astia::usz count) {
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

__attribute__((weak)) int memcmp(const void* first, const void* second, astia::usz count) {
    const auto* left  = static_cast<const unsigned char*>(first);
    const auto* right = static_cast<const unsigned char*>(second);

    for (astia::usz index = 0; index < count; ++index) {
        if (left[index] != right[index])
            return left[index] < right[index] ? -1 : 1;
    }

    return 0;
}
}
