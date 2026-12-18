// Host test for the ARMv7 signal-context decisions and the fault-status
// translation the abort path hands to the generic fault hook.
//
// The capture helpers in src/arch/armv7/signal.cpp read the banked user
// registers with ARM inline assembly, so they cannot be compiled for the
// host.  What they produce is this test's input: a signal-context image
// validated exactly as sigreturn validates it, plus the DFSR/IFSR classes
// that decide SEGV_MAPERR versus SEGV_ACCERR.

#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>

#include "fault_dispatch.hpp"
#include "signal_context.hpp"
#include "test.hpp"

namespace {
    using namespace astia;
    using namespace astia::arch;

    constexpr u32 arm_state_cpsr = armv7::cpsr_user_mode;
    constexpr u32 thumb_cpsr     = armv7::cpsr_user_mode | armv7::cpsr_thumb_bit;

    constexpr u32 user_pc = 0x00040000;

    astia_armv7_signal_context_t user_image() {
        astia_armv7_signal_context_t image{};

        image.image.mode = 0; // ordinary return image
        image.image.pc   = user_pc;
        image.image.cpsr = arm_state_cpsr;
        image.image.sp   = 0x00100000;
        image.blocked    = 0x5a5a;

        return image;
    }
} // namespace

ASTIA_TEST(armv7_fault_status_translation_is_maperr) {
    // Short-descriptor DFSR/IFSR: translation faults are section (5) and
    // page (7) codes, with the write bit in FSR[11] not changing the class.
    ASTIA_CHECK(armv7::classify_fault(0x5) == armv7::fault_class::translation);
    ASTIA_CHECK(armv7::classify_fault(0x7) == armv7::fault_class::translation);
    ASTIA_CHECK(armv7::generic_fault_error(0x5) == 0);
    ASTIA_CHECK(armv7::generic_fault_error(0x7) == 0);
    ASTIA_CHECK(armv7::generic_fault_error((1u << 11) | 0x5) == 0);
    ASTIA_CHECK(armv7::generic_fault_error((1u << 11) | 0x7) == 0);

    // Short-descriptor status is FSR[10,3:0]: the domain field (FSR[8:5])
    // must never leak into the class, and FS[4] comes from bit 10.
    ASTIA_CHECK(armv7::classify_fault((1u << 5) | 0x5) ==
                armv7::fault_class::translation);
    ASTIA_CHECK(armv7::classify_fault((3u << 5) | 0x7) ==
                armv7::fault_class::translation);
    ASTIA_CHECK(armv7::classify_fault((1u << 10) | 0x5) == armv7::fault_class::other);

    // Long-descriptor (LPAE) format: FSR[9] set, 6-bit status in FSR[5:0].
    ASTIA_CHECK(armv7::classify_fault((1u << 9) | 0x5) ==
                armv7::fault_class::translation);
    ASTIA_CHECK(armv7::classify_fault((1u << 9) | 0x7) ==
                armv7::fault_class::translation);
    ASTIA_CHECK(armv7::classify_fault((1u << 9) | 0x6) ==
                armv7::fault_class::translation);
    ASTIA_CHECK(armv7::generic_fault_error((1u << 9) | 0x5) == 0);
    // Access-flag faults (0x8-0xb) have a valid translation: ACCERR.
    ASTIA_CHECK(armv7::generic_fault_error((1u << 9) | 0x9) == 1);
}

ASTIA_TEST(armv7_fault_status_translation_is_accerr) {
    // Short-descriptor permission faults: section (13) and page (15).
    ASTIA_CHECK(armv7::classify_fault(0xd) == armv7::fault_class::permission);
    ASTIA_CHECK(armv7::classify_fault(0xf) == armv7::fault_class::permission);
    ASTIA_CHECK(armv7::generic_fault_error(0xd) == 1);
    ASTIA_CHECK(armv7::generic_fault_error(0xf) == 1);

    // Long-descriptor permission faults.
    ASTIA_CHECK(armv7::classify_fault((1u << 9) | 0xd) == armv7::fault_class::permission);
    ASTIA_CHECK(armv7::classify_fault((1u << 9) | 0xe) == armv7::fault_class::permission);
    ASTIA_CHECK(armv7::generic_fault_error((1u << 9) | 0xf) == 1);

    // Alignment faults and an undefined instruction (zero status) are not
    // missing translations either.
    ASTIA_CHECK(armv7::generic_fault_error(0x1) == 1);
    ASTIA_CHECK(armv7::generic_fault_error(0) == 1);
}

ASTIA_TEST(armv7_signal_context_accepts_syscall_image) {
    auto image = user_image();

    const signal_restore_state state = armv7::validate_signal_context_image(image);

    ASTIA_CHECK(state.valid);
    ASTIA_CHECK(!state.faults);
    ASTIA_CHECK(state.blocked == image.blocked);
    ASTIA_CHECK(!state.alt_stack);

    image.flags = armv7::signal_context_alt_stack;

    const signal_restore_state alt = armv7::validate_signal_context_image(image);

    ASTIA_CHECK(alt.valid);
    ASTIA_CHECK(alt.alt_stack);
}

ASTIA_TEST(armv7_signal_context_rejects_non_user_images) {
    auto image = user_image();

    image.image.pc = 0;

    ASTIA_CHECK(!armv7::validate_signal_context_image(image).valid);

    image            = user_image();
    image.image.mode = 3; // beyond ordinary/signal/sigreturn

    ASTIA_CHECK(!armv7::validate_signal_context_image(image).valid);

    // SVC mode would resume user code in a privileged mode.
    image            = user_image();
    image.image.cpsr = 0x13;

    ASTIA_CHECK(!armv7::validate_signal_context_image(image).valid);
}

ASTIA_TEST(armv7_signal_fault_context_resumes_only_after_a_repair) {
    auto image = user_image();

    image.flags    = armv7::signal_context_fault;
    image.fault_pc = image.image.pc;

    // Untouched fault image: sigreturn takes the default action.
    ASTIA_CHECK(armv7::validate_signal_context_image(image).faults);

    // A handler that repairs the mapping clears the fault flag and retries
    // the faulting instruction at the same PC.
    image.flags = 0;

    ASTIA_CHECK(!armv7::validate_signal_context_image(image).faults);

    // A handler that skips the faulting instruction just moves PC.
    image          = user_image();
    image.flags    = armv7::signal_context_fault;
    image.fault_pc = image.image.pc;
    image.image.pc = user_pc + 8;

    const signal_restore_state moved = armv7::validate_signal_context_image(image);

    ASTIA_CHECK(moved.valid);
    ASTIA_CHECK(!moved.faults);
}

ASTIA_TEST(armv7_signal_thumb_context_needs_an_arm_rewrite) {
    auto image = user_image();

    image.image.cpsr = thumb_cpsr;

    // The stubs are ARM-state only: a Thumb resume is refused even when the
    // image did not come from a fault.
    ASTIA_CHECK(armv7::validate_signal_context_image(image).valid);
    ASTIA_CHECK(armv7::validate_signal_context_image(image).faults);

    // Clearing T and moving PC to an ARM address is the supported resume.
    image.image.cpsr = arm_state_cpsr;
    image.image.pc   = user_pc + 4;

    ASTIA_CHECK(!armv7::validate_signal_context_image(image).faults);

    // Clearing T alone keeps the faulting PC: still an unrepaired fault.
    image            = user_image();
    image.flags      = armv7::signal_context_fault;
    image.fault_pc   = image.image.pc;
    image.image.cpsr = thumb_cpsr;

    ASTIA_CHECK(armv7::validate_signal_context_image(image).faults);
}
