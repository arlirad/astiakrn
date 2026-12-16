#include "cpu.hpp"

// Minimal compiler runtime for 32-bit PowerPC.  The e500 core has no integer
// divide instruction, so Clang lowers `/` and `%` to these helpers.  The
// implementations are plain restoring division; they use 64-bit intermediates
// (which PPC32 expands inline) but never divide themselves.

extern "C" {
    unsigned int __udivsi3(unsigned int numerator, unsigned int denominator) {
        if (denominator == 0)
            return 0;

        unsigned int quotient = 0;
        unsigned long long remainder = 0;

        for (int bit = 31; bit >= 0; --bit) {
            remainder = (remainder << 1) | ((numerator >> bit) & 1u);
            if (remainder >= denominator) {
                remainder -= denominator;
                quotient |= 1u << bit;
            }
        }

        return quotient;
    }

    unsigned int __umodsi3(unsigned int numerator, unsigned int denominator) {
        if (denominator == 0)
            return 0;

        unsigned long long remainder = 0;

        for (int bit = 31; bit >= 0; --bit) {
            remainder = (remainder << 1) | ((numerator >> bit) & 1u);
            if (remainder >= denominator)
                remainder -= denominator;
        }

        return static_cast<unsigned int>(remainder);
    }

    int __divsi3(int numerator, int denominator) {
        const bool negative = (numerator < 0) != (denominator < 0);

        unsigned int left  = numerator < 0 ? 0u - static_cast<unsigned int>(numerator)
                                          : static_cast<unsigned int>(numerator);
        unsigned int right = denominator < 0
                                 ? 0u - static_cast<unsigned int>(denominator)
                                 : static_cast<unsigned int>(denominator);

        const unsigned int result = __udivsi3(left, right);

        return negative ? -static_cast<int>(result) : static_cast<int>(result);
    }

    int __modsi3(int numerator, int denominator) {
        const bool negative = numerator < 0;

        unsigned int left  = numerator < 0 ? 0u - static_cast<unsigned int>(numerator)
                                          : static_cast<unsigned int>(numerator);
        unsigned int right = denominator < 0
                                 ? 0u - static_cast<unsigned int>(denominator)
                                 : static_cast<unsigned int>(denominator);

        const unsigned int result = __umodsi3(left, right);

        return negative ? -static_cast<int>(result) : static_cast<int>(result);
    }
}

// The bring-up image has no heap; these weak hooks satisfy the C++ deletion
// paths a virtual destructor may emit.  A real allocator can override them
// once the memory subsystem is linked.
__attribute__((weak)) void operator delete(void* pointer) noexcept {
    (void) pointer;
}

__attribute__((weak)) void operator delete(void* pointer,
                                          unsigned long size) noexcept {
    (void) pointer;
    (void) size;
}

__attribute__((weak)) void operator delete[](void* pointer) noexcept {
    (void) pointer;
}

__attribute__((weak)) void operator delete[](void* pointer,
                                            unsigned long size) noexcept {
    (void) pointer;
    (void) size;
}

extern "C" [[noreturn]] void __cxa_pure_virtual() {
    astia::arch::ppc::halt();
}

