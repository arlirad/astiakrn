// Host layout test for the SPARC64 context FPU image.
//
// The switch assembly addresses the FPU image by offset and the fork wiring
// will copy it whole.  The host cannot execute SPARC instructions, but it can
// pin the C++ layout both sides rely on.

#include "context.hpp"
#include "support/test.hpp"

namespace {
    using namespace astia;
}

ASTIA_TEST(sparc64_context_fpu_image_layout_is_pinned) {
    ASTIA_CHECK(sizeof(arch::fpu_state) == 0x110);
    ASTIA_CHECK(__builtin_offsetof(arch::fpu_state, regs) == 0x000);
    ASTIA_CHECK(__builtin_offsetof(arch::fpu_state, fsr) == 0x100);
    ASTIA_CHECK(__builtin_offsetof(arch::fpu_state, fprs) == 0x108);
    ASTIA_CHECK(__builtin_offsetof(arch::fpu_state, valid) == 0x10c);

    ASTIA_CHECK(__builtin_offsetof(arch::context, fpu) == 0x98);
    ASTIA_CHECK(__builtin_offsetof(arch::context, spill) == 0x1a8);
    ASTIA_CHECK(sizeof(arch::context) == 0x1a8 + sizeof(arch::spill_state));

    // The V9 load/store displacement is a signed 13-bit immediate and
    // clang's integrated assembler truncates an out-of-range one silently.
    // Every byte the switch assembly touches must stay inside it.
    constexpr astia::usz reachable = __builtin_offsetof(arch::context, fpu) +
                                     __builtin_offsetof(arch::fpu_state, valid);

    ASTIA_CHECK(reachable <= 0xfff);
    ASTIA_CHECK(__builtin_offsetof(arch::context, fpu) + sizeof(arch::fpu_state) - 1 <=
                0xfff);
}

ASTIA_TEST(sparc64_context_starts_with_an_invalid_fpu_image) {
    astia::arch::context value{};

    // A fresh context must load a zeroed file, never another thread's.
    ASTIA_CHECK(value.fpu.valid == 0);
    ASTIA_CHECK(value.fpu.fsr == 0);
    ASTIA_CHECK(value.fpu.fprs == 0);

    for (const astia::u64 reg : value.fpu.regs) {
        ASTIA_CHECK(reg == 0);
    }
}
