#include <astia/memory.hpp>

// Large copies go through the CPU's string engine: ERMSB makes `rep movsb`
// competitive with vector copies for the sizes the framebuffer scroll moves,
// and it needs no SSE/XMM state, which the kernel deliberately does not keep.
// The portable loops remain for other architectures and for overlapping
// backwards moves.
extern "C" {

void* memset(void* dst, int value, astia::usz count) {
    auto*      out  = static_cast<astia::u8*>(dst);
    const auto byte = static_cast<astia::u8>(value);

#if defined(__x86_64__)
    if (count != 0) {
        asm volatile("cld; rep stosb" : "+D"(out), "+c"(count) : "a"(byte) : "memory");
    }

    return dst;
#else
    for (astia::usz i = 0; i < count; ++i) {
        out[i] = byte;
    }

    return dst;
#endif
}

void* memcpy(void* dst, const void* src, astia::usz count) {
    auto*       out = static_cast<astia::u8*>(dst);
    const auto* in  = static_cast<const astia::u8*>(src);

#if defined(__x86_64__)
    if (count != 0) {
        asm volatile("cld; rep movsb" : "+D"(out), "+S"(in), "+c"(count) : : "memory");
    }

    return dst;
#else
    for (astia::usz i = 0; i < count; ++i) {
        out[i] = in[i];
    }

    return dst;
#endif
}

void* memmove(void* dst, const void* src, astia::usz count) {
    auto*       out = static_cast<astia::u8*>(dst);
    const auto* in  = static_cast<const astia::u8*>(src);

    if (out == in || count == 0)
        return dst;

    if (out < in || out >= in + count)
        return memcpy(dst, src, count);

    for (astia::usz i = count; i != 0; --i) {
        out[i - 1] = in[i - 1];
    }

    return dst;
}

int memcmp(const void* lhs, const void* rhs, astia::usz count) {
    const auto* a = static_cast<const astia::u8*>(lhs);
    const auto* b = static_cast<const astia::u8*>(rhs);

    for (astia::usz i = 0; i < count; ++i) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }

    return 0;
}

} // extern "C"
