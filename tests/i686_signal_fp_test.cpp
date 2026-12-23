// Host test for the i686 signal-frame FP/SSE image.
//
// The i686 context TU is 32-bit-only, but the compact FP conversion lives in
// a header shared with the shipping code (src/arch/i686/cpu/signal_fp.hpp)
// and uses only FXSAVE/FXRSTOR plus fixed-offset field copies, which behave
// identically inside a 64-bit host process.  The test loads a known
// x87/XMM/MXCSR state, captures it through the shipping helper and checks the
// signal-context fields, then edits the image and restores it, checking the
// live registers with FXSAVE.
//
// XMM registers are caller-saved, so everything that can clobber them
// (zero-initialized buffers) is set up before the known state is loaded, and
// the state is loaded immediately before the helper call.

#include <astia/arch/signal_context.h>

#include "signal_fp.hpp"
#include "support/test.hpp"

namespace {
    using namespace astia;
    using namespace astia::arch;

    constexpr u32 known_mxcsr = 0x5F80u;               // all exceptions masked
    constexpr u64 known_st0   = 0x3FF8000000000000ull; // 1.5 as a double

    constexpr usz fx_area_bytes = 512;
    constexpr usz fx_xmm_offset = 160;

    /// Load XMM0-7 from `markers`, ST(0) = 1.5 and MXCSR = `mxcsr`.
    void load_known_fp(const u8* markers, u32 mxcsr) {
        asm volatile("fninit\n\t"
                     "fldl %[st0]\n\t"
                     "movdqa 0(%[markers]), %%xmm0\n\t"
                     "movdqa 16(%[markers]), %%xmm1\n\t"
                     "movdqa 32(%[markers]), %%xmm2\n\t"
                     "movdqa 48(%[markers]), %%xmm3\n\t"
                     "movdqa 64(%[markers]), %%xmm4\n\t"
                     "movdqa 80(%[markers]), %%xmm5\n\t"
                     "movdqa 96(%[markers]), %%xmm6\n\t"
                     "movdqa 112(%[markers]), %%xmm7\n\t"
                     "ldmxcsr %[mxcsr]"
                     :
                     : [markers] "r"(markers), [st0] "m"(known_st0), [mxcsr] "m"(mxcsr)
                     : "memory");
    }

    /// Leave the process in the architectural default FP state.
    void reset_fp() {
        const u32 mxcsr = 0x1F80u;

        asm volatile("fninit\n\t"
                     "ldmxcsr %[mxcsr]"
                     :
                     : [mxcsr] "m"(mxcsr)
                     : "memory");
    }

    void snapshot_fx(u8* area) {
        asm volatile("fxsave %0" : "=m"(*area) : : "memory");
    }

    u32 fx_mxcsr(const u8* area) {
        u32 value = 0;

        __builtin_memcpy(&value, area + 24, 4);

        return value;
    }
} // namespace

ASTIA_TEST(i686_signal_capture_keeps_xmm_x87_and_mxcsr) {
    alignas(16) u8 markers[128];

    for (usz i = 0; i < sizeof markers; ++i) {
        markers[i] = static_cast<u8>(0xA0 + i);
    }

    astia_i686_signal_context_t saved{};

    load_known_fp(markers, known_mxcsr);
    capture_signal_fp(saved);
    reset_fp();

    ASTIA_CHECK(saved.mxcsr == known_mxcsr);

    for (u32 reg = 0; reg < 8; ++reg) {
        ASTIA_CHECK(__builtin_memcmp(saved.fp_xmm[reg], markers + reg * 16, 16) == 0);
    }

    // ST(0) holds 1.5: the low 10 bytes are non-zero and the tag is not empty.
    bool st_nonzero = false;

    for (u32 byte = 0; byte < 10; ++byte) {
        st_nonzero = st_nonzero || saved.fp_st[0][byte] != 0;
    }

    ASTIA_CHECK(st_nonzero);
    ASTIA_CHECK((saved.fp_tag & 0x3u) != 0x3u); // ST(0) not empty
}

ASTIA_TEST(i686_signal_restore_reloads_xmm_x87_and_masks_mxcsr) {
    alignas(16) u8 markers[128];

    for (usz i = 0; i < sizeof markers; ++i) {
        markers[i] = static_cast<u8>(0x30 + i);
    }

    astia_i686_signal_context_t saved{};

    for (u32 reg = 0; reg < 8; ++reg) {
        __builtin_memcpy(saved.fp_xmm[reg], markers + reg * 16, 16);
    }

    saved.fp_control = 0x027F;
    saved.fp_tag     = 0xFF; // empty x87 stack
    // Reserved bits must never reach FXRSTOR: the helper masks with the
    // CPU's own MXCSR_MASK.
    saved.mxcsr = 0xDEAD0000u | known_mxcsr;

    // Declared before the restore: zero-initializing a 512-byte buffer after
    // it could clobber the XMM registers with SSE stores before the snapshot.
    alignas(16) u8 actual[fx_area_bytes];

    restore_signal_fp(saved);

    snapshot_fx(actual);
    reset_fp();

    ASTIA_CHECK(fx_mxcsr(actual) == known_mxcsr);

    for (u32 reg = 0; reg < 8; ++reg) {
        ASTIA_CHECK(__builtin_memcmp(actual + fx_xmm_offset + reg * 16,
                                     markers + reg * 16, 16) == 0);
    }

    u16 control = 0;

    __builtin_memcpy(&control, actual, 2);
    ASTIA_CHECK(control == saved.fp_control);
}
