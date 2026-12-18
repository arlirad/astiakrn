#pragma once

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
} // namespace astia::arch::ppc
