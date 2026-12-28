// Host test for the SPARC64 signal-context FP extension ABI pins.
//
// The SPARC64 signal entry and sigreturn consume the context by offset, so
// the layout is pinned in the public header.  The host cannot execute SPARC
// instructions; this test compiles the overlay header for the host ABI and
// checks the offsets, sizes and the version sentinel that keep an old context
// distinguishable from a live FP image.

#include <astia/arch/signal_context.h>

#include "support/test.hpp"

namespace {
    using namespace astia;

    constexpr usz base_bytes = 0xf8;
    constexpr usz fp_bytes   = 0x118;
    constexpr usz v2_bytes   = 0x210;
} // namespace

ASTIA_TEST(sparc64_signal_context_fp_extension_layout_is_pinned) {
    ASTIA_CHECK(ASTIA_SPARC64_SIGNAL_FP_VERSION == 1u);

    ASTIA_CHECK(sizeof(astia_sparc64_signal_context_t) == base_bytes);
    ASTIA_CHECK(sizeof(astia_sparc64_signal_fp_t) == fp_bytes);
    ASTIA_CHECK(sizeof(astia_sparc64_signal_context_v2_t) == v2_bytes);
    ASTIA_CHECK(offsetof(astia_sparc64_signal_context_v2_t, fp) == base_bytes);

    ASTIA_CHECK(offsetof(astia_sparc64_signal_fp_t, regs) == 0);
    ASTIA_CHECK(offsetof(astia_sparc64_signal_fp_t, fsr) == 0x100);
    ASTIA_CHECK(offsetof(astia_sparc64_signal_fp_t, fprs) == 0x108);
    ASTIA_CHECK(offsetof(astia_sparc64_signal_fp_t, version) == 0x10c);
    ASTIA_CHECK(offsetof(astia_sparc64_signal_fp_t, reserved) == 0x110);

    // The assembly moves regs[] as doubleword registers.
    ASTIA_CHECK((offsetof(astia_sparc64_signal_context_v2_t, fp) +
                 offsetof(astia_sparc64_signal_fp_t, regs)) %
                    8 ==
                0);
}

ASTIA_TEST(sparc64_signal_context_zero_fp_tail_means_legacy) {
    astia_sparc64_signal_context_v2_t context{};

    // A context written before the extension existed is zeroed there, and
    // sigreturn leaves the live FP file alone for any non-matching version.
    ASTIA_CHECK(context.fp.version == 0);
    ASTIA_CHECK(context.fp.version != ASTIA_SPARC64_SIGNAL_FP_VERSION);

    context.fp.version = ASTIA_SPARC64_SIGNAL_FP_VERSION;

    ASTIA_CHECK(context.fp.version == 1);
}
