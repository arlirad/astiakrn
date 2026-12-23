// Host layout test for the SPARC64 context FPU image.
//
// The switch assembly addresses the FPU image by offset and the fork wiring
// will copy it whole.  The host cannot execute SPARC instructions, but it can
// pin the C++ layout both sides rely on.

#include "context.hpp"
#include "support/test.hpp"

ASTIA_TEST(sparc64_context_fpu_image_layout_is_pinned) {
    using namespace astia;

    ASTIA_CHECK(__builtin_offsetof(arch::context, f) == 0x98);
    ASTIA_CHECK(__builtin_offsetof(arch::context, fsr) == 0x198);
    ASTIA_CHECK(__builtin_offsetof(arch::context, fprs) == 0x1a0);
    ASTIA_CHECK(__builtin_offsetof(arch::context, valid) == 0x1a4);
    ASTIA_CHECK(__builtin_offsetof(arch::context, spill) == 0x1a8);

    // The 32 doubleword registers are contiguous, so the assembly can walk
    // them with one 8-byte stride and no hole before FSR.
    ASTIA_CHECK(__builtin_offsetof(arch::context, f) + 32 * sizeof(u64) ==
                __builtin_offsetof(arch::context, fsr));

    // The V9 load/store displacement is a signed 13-bit immediate and
    // clang's integrated assembler truncates an out-of-range one silently.
    // Every byte the switch assembly touches must stay inside it.
    ASTIA_CHECK(__builtin_offsetof(arch::context, valid) <= 0xfff);
    ASTIA_CHECK(__builtin_offsetof(arch::context, f) + 32 * sizeof(u64) - 1 <= 0xfff);
}

ASTIA_TEST(sparc64_context_fpu_defaults_to_invalid) {
    astia::arch::context value{};

    // A fresh context must load a zeroed file, never another thread's.
    ASTIA_CHECK(value.valid == 0);
    ASTIA_CHECK(value.fprs == 0);
    ASTIA_CHECK(value.fsr == 0);

    for (const astia::u64 reg : value.f) {
        ASTIA_CHECK(reg == 0);
    }
}
