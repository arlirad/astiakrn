#pragma once

#include <astia/arch/signal_context.h>
#include <astia/arch/user_layout.hpp>
#include <astia/common.hpp>

#include "msr.hpp"

// Pure policy for the image sigreturn restores.  Kept out of
// generic_support.cpp so the host unit test can exercise every case without
// the kernel's assembly or the live CPU state.
namespace astia::arch::ppc {
    /// A restored NIP is a ppc32 instruction address; the ppc32 EABI keeps the
    /// stack pointer 16-byte aligned at every call boundary (the linkage area
    /// is 8 bytes).
    inline constexpr u32 user_instruction_alignment = 4;
    inline constexpr u32 user_stack_alignment       = 16;

    /// The saved-image fields the restore policy inspects.
    struct restore_image {
        u32 srr0;
        u32 srr1;
        u32 sp;
    };

    /// True when `image` may be loaded by rfi: every MSR bit is in the fixed
    /// allowlist and the mandatory bits are present, and srr0/sp are aligned
    /// addresses inside the user layout window [image_base, address_limit).
    /// The window excludes the low kernel identity mapping and CCSR at the
    /// top of this unified-address-space port.
    constexpr bool restorable_image(const restore_image& image,
                                    u32 msr_allowlist = user_msr_allowlist,
                                    u32 msr_required  = user_msr_restore_required) {
        if ((image.srr1 & ~msr_allowlist) != 0 ||
            (image.srr1 & msr_required) != msr_required)
            return false;

        if (image.srr0 < user_layout_policy::image_base ||
            image.srr0 >= user_layout_policy::address_limit ||
            (image.srr0 & (user_instruction_alignment - 1)) != 0)
            return false;

        if (image.sp < user_layout_policy::image_base ||
            image.sp >= user_layout_policy::address_limit ||
            (image.sp & (user_stack_alignment - 1)) != 0)
            return false;

        return true;
    }

    /// The FP tail and the return image must agree.  Version 0 is a context
    /// captured without a live FPR file, so it may only resume an image that
    /// cannot use one; a current version requires MSR[FP] in the image (the
    /// file was captured because FP was enabled) and any other version is
    /// unknown.  A forged mismatch would leave the resumed thread with an FP
    /// file that does not belong to it, so sigreturn rejects it.
    constexpr bool fp_image_consistent(u32 version, u32 srr1) {
        const bool fp_enabled = floating_point_enabled(srr1);

        if (version == 0)
            return !fp_enabled;

        return version == ASTIA_PPC_SIGNAL_FP_VERSION && fp_enabled;
    }

    /// Whether restore_signal may install the FP tail: only a consistent,
    /// current image.  The context.S helper re-checks both conditions before
    /// executing an FP instruction.
    constexpr bool fp_image_restorable(u32 version, u32 srr1) {
        return version == ASTIA_PPC_SIGNAL_FP_VERSION &&
               fp_image_consistent(version, srr1);
    }
} // namespace astia::arch::ppc
