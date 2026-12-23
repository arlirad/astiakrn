// Host test for the x86_64 signal-context FXSAVE round trip.
//
// The host build is x86_64, so the shipping src/arch/x86_64/cpu/context.cpp is
// compiled in (with -mgeneral-regs-only, the same guarantee the kernel relies
// on) and driven directly: capture loads known x87/XMM/MXCSR values and checks
// the FXSAVE image, restore reloads an (edited) image and checks the live
// registers afterwards.  This TU itself cannot use -mgeneral-regs-only because
// the host C++ headers require long-double support; the FP values are set and
// read only through inline asm with memory clobbers, and the zero-initialized
// buffers are declared before the FP values are loaded.

#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>

#include "cpu/exception_fixup.hpp"
#include "support/test.hpp"

namespace {
    using namespace astia;
    using namespace astia::arch;

    constexpr u32 known_mxcsr = 0x5F80u; // all exceptions masked, round down
    constexpr u64 known_st0   = 0x3FF8000000000000ull; // 1.5 as a double

    /// Load a known x87/XMM/MXCSR state and snapshot it with FXSAVE.
    void load_known_fp(astia_x86_64_fx_t& image, const u8* markers, u32 mxcsr) {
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
                     "movdqa 128(%[markers]), %%xmm8\n\t"
                     "movdqa 144(%[markers]), %%xmm9\n\t"
                     "movdqa 160(%[markers]), %%xmm10\n\t"
                     "movdqa 176(%[markers]), %%xmm11\n\t"
                     "movdqa 192(%[markers]), %%xmm12\n\t"
                     "movdqa 208(%[markers]), %%xmm13\n\t"
                     "movdqa 224(%[markers]), %%xmm14\n\t"
                     "movdqa 240(%[markers]), %%xmm15\n\t"
                     "ldmxcsr %[mxcsr]\n\t"
                     "fxsave64 %[image]"
                     : [image] "=m"(image)
                     : [markers] "r"(markers), [st0] "m"(known_st0), [mxcsr] "m"(mxcsr)
                     : "memory");
    }

    astia_x86_64_signal_context_t& context_at(void* storage) {
        return *static_cast<astia_x86_64_signal_context_t*>(storage);
    }

    constexpr usz context_capacity = max_signal_context_bytes;
} // namespace

ASTIA_TEST(x86_64_signal_capture_saves_x87_xmm_and_mxcsr) {
    alignas(16) u8 markers[256];

    for (usz i = 0; i < sizeof markers; ++i) {
        markers[i] = static_cast<u8>(0xA0 + i);
    }

    alignas(16) astia_x86_64_fx_t expected;
    syscall_return                image;
    alignas(16) u8                syscall_storage[context_capacity]{};
    alignas(16) u8                fault_storage[context_capacity]{};
    interrupt_frame               frame{};

    frame.rip    = 0x400000;
    frame.rsp    = 0x700000;
    frame.rflags = 0x202;

    load_known_fp(expected, markers, known_mxcsr);

    capture_signal_context(syscall_storage, image, 0, 0, false);
    capture_fault_signal_context(fault_storage, frame, 0, false);

    const auto& syscall_saved = context_at(syscall_storage);
    const auto& fault_saved   = context_at(fault_storage);

    ASTIA_CHECK(syscall_saved.fx.mxcsr == expected.mxcsr);
    ASTIA_CHECK(
        __builtin_memcmp(syscall_saved.fx.xmm, expected.xmm, sizeof expected.xmm) == 0);
    ASTIA_CHECK(__builtin_memcmp(syscall_saved.fx.st[0], expected.st[0], 16) == 0);

    ASTIA_CHECK(fault_saved.fx.mxcsr == expected.mxcsr);
    ASTIA_CHECK(__builtin_memcmp(fault_saved.fx.xmm, expected.xmm, sizeof expected.xmm) ==
                0);
    ASTIA_CHECK(__builtin_memcmp(fault_saved.fx.st[0], expected.st[0], 16) == 0);
}

ASTIA_TEST(x86_64_signal_restore_reloads_fx_image) {
    alignas(16) u8 markers[256];

    for (usz i = 0; i < sizeof markers; ++i) {
        markers[i] = static_cast<u8>(0x30 + i);
    }

    alignas(16) astia_x86_64_fx_t expected;
    alignas(16) u8                storage[context_capacity]{};
    syscall_return                image;
    alignas(16) astia_x86_64_fx_t actual;

    auto& saved = context_at(storage);

    load_known_fp(expected, markers, known_mxcsr);

    saved.rax    = 0x1234;
    saved.rip    = 0x400000;
    saved.rsp    = 0x700000;
    saved.rflags = 0x202;
    saved.fx     = expected;

    // What a handler might do to the saved image: edit the x87 control word,
    // every XMM register, and MXCSR (including reserved bits that FXRSTOR
    // would reject with #GP if they reached it unmasked).
    saved.fx.fcw = 0x027F;

    for (usz reg = 0; reg < 16; ++reg) {
        for (usz byte = 0; byte < 16; ++byte) {
            saved.fx.xmm[reg][byte] ^= 0x5A;
        }
    }

    saved.fx.mxcsr = 0xDEAD0000u | known_mxcsr;

    const i64 resumed = image.restore_signal(storage);

    asm volatile("fxsave64 %0" : "=m"(actual));

    ASTIA_CHECK(resumed == 0x1234);
    ASTIA_CHECK(actual.mxcsr == known_mxcsr);
    ASTIA_CHECK(actual.fcw == saved.fx.fcw);
    ASTIA_CHECK(__builtin_memcmp(actual.xmm, saved.fx.xmm, sizeof actual.xmm) == 0);
    ASTIA_CHECK(__builtin_memcmp(actual.st[0], saved.fx.st[0], 16) == 0);
}

ASTIA_TEST(x86_64_signal_restore_masks_every_exception_when_none_are_masked) {
    alignas(16) u8                storage[context_capacity]{};
    syscall_return                image;
    alignas(16) astia_x86_64_fx_t actual;

    auto& saved = context_at(storage);

    saved.rip      = 0x400000;
    saved.rsp      = 0x700000;
    saved.rflags   = 0x202;
    saved.fx.mxcsr = 0; // unmask every exception

    // Make the live value distinguishable from the expected fallback.
    u32 live_mxcsr = known_mxcsr;

    asm volatile("ldmxcsr %0" : : "m"(live_mxcsr));

    image.restore_signal(storage);

    asm volatile("fxsave64 %0" : "=m"(actual));

    ASTIA_CHECK(actual.mxcsr == 0x1F80u);
}

ASTIA_TEST(x86_64_signal_fixup_resumes_a_faulted_fxrstor) {
    using astia::arch::x86_64::apply_exception_fixup;

    interrupt_frame frame{};

    frame.vector = 13;   // #GP
    frame.cs     = 0x08; // ring-0 code selector
    frame.rip    = reinterpret_cast<u64>(astia_fxrstor_fault_start);

    ASTIA_CHECK(apply_exception_fixup(frame));
    ASTIA_CHECK(frame.rip == reinterpret_cast<u64>(astia_fxrstor_fixup));

    frame.rip = reinterpret_cast<u64>(astia_fxrstor_fault_start) - 1;

    ASTIA_CHECK(!apply_exception_fixup(frame));

    frame.rip = reinterpret_cast<u64>(astia_fxrstor_fault_end);

    ASTIA_CHECK(!apply_exception_fixup(frame));

    // Another exception with a RIP in the window is not ours to resume.
    frame.vector = 14; // #PF
    frame.rip    = reinterpret_cast<u64>(astia_fxrstor_fault_start);

    ASTIA_CHECK(!apply_exception_fixup(frame));

    // A ring-3 fault keeps its signal path even inside the window.
    frame.vector = 13;
    frame.rip    = reinterpret_cast<u64>(astia_fxrstor_fault_start);
    frame.cs     = 0x23;

    ASTIA_CHECK(!apply_exception_fixup(frame));
}
