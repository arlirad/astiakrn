// 64-bit division helpers for RV32.
//
// The RISC-V 32-bit port links no compiler runtime (libgcc/compiler-rt), so
// the calls clang emits for 64-bit division are provided here as a plain
// shift-subtract loop over 32-bit words.  Keeping the implementation free of
// a 64-bit division operator avoids re-entering the same helper.

#include <astia/common.hpp>

namespace {
    [[gnu::noinline]] astia::u64 divide(astia::u64 dividend, astia::u64 divisor,
                                        astia::u64& remainder) {
        if (divisor == 0) {
            remainder = 0;

            return ~astia::u64{0};
        }

        astia::u64 quotient = 0;
        astia::u64 rest     = 0;

        for (int bit = 63; bit >= 0; --bit) {
            rest = (rest << 1) | ((dividend >> bit) & 1u);
            if (rest >= divisor) {
                rest -= divisor;
                quotient |= astia::u64{1} << bit;
            }
        }

        remainder = rest;

        return quotient;
    }
} // namespace

extern "C" astia::u64 __udivdi3(astia::u64 dividend, astia::u64 divisor) {
    astia::u64 remainder = 0;

    return divide(dividend, divisor, remainder);
}

extern "C" astia::u64 __umoddi3(astia::u64 dividend, astia::u64 divisor) {
    astia::u64 remainder = 0;

    (void) divide(dividend, divisor, remainder);

    return remainder;
}
