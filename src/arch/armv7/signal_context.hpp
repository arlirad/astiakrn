#pragma once

#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/common.hpp>

// Pure interpretation of the ARMv7 signal-context image.  signal.cpp owns the
// capture side (it reads the banked user registers); the decisions taken on a
// context copied back from user memory live here so a host test can cover them
// without the port's inline-assembly helpers.
namespace astia::arch::armv7 {
    inline constexpr u32 signal_context_alt_stack = 1u << 0;
    inline constexpr u32 signal_context_fault     = 1u << 1;

    inline constexpr u32 cpsr_mode_mask = 0x1fu;
    inline constexpr u32 cpsr_user_mode = 0x10u;
    inline constexpr u32 cpsr_thumb_bit = 1u << 5;

    [[nodiscard]] constexpr bool user_mode_cpsr(u32 cpsr) noexcept {
        return (cpsr & cpsr_mode_mask) == cpsr_user_mode;
    }

    /// What restoring `image` through sigreturn implies.
    ///
    /// `valid` rejects images that cannot describe a user resume.  `faults`
    /// selects the default SIGSEGV action instead of a restore; it follows
    /// the other ports: a fault image that still resumes at the saved fault
    /// PC is refused, so a handler either clears the fault flag after
    /// repairing the mapping (retry the faulting instruction) or rewrites PC
    /// (skip it).  Both escape hatches work because sigreturn copies the
    /// handler-visible context back in.
    ///
    /// A Thumb image is treated the same way: the exception stubs in
    /// vector.S are ARM-state only (the SVC and undefined-instruction return
    /// addresses differ by state, the dispatchers decode ARM instructions,
    /// and the handler entry always resumes in ARM state), so a T-bit
    /// context cannot be resumed faithfully.  Clearing T and rewriting PC to
    /// an ARM address is the supported way for a handler to resume anyway.
    [[nodiscard]] constexpr signal_restore_state
    validate_signal_context_image(const astia_armv7_signal_context_t& image) noexcept {
        signal_restore_state state{};

        if (image.image.mode > 2 || image.image.pc == 0 ||
            !user_mode_cpsr(image.image.cpsr))
            return state;

        state.valid = true;

        const bool thumb = (image.image.cpsr & cpsr_thumb_bit) != 0;
        const bool unrepaired_fault =
            (image.flags & signal_context_fault) != 0 && image.image.pc == image.fault_pc;

        state.faults    = thumb || unrepaired_fault;
        state.blocked   = image.blocked;
        state.alt_stack = (image.flags & signal_context_alt_stack) != 0;

        return state;
    }
} // namespace astia::arch::armv7
