#pragma once

#include <astia/common.hpp>

// Book E (e500) exception frame built by src/arch/ppc/vectors.S.  It lives in
// the generic include tree so both the bring-up stage and the generic kernel
// overlay describe the same layout.

namespace astia::arch::ppc {
    /// Register image built by vectors.S.  Field order and size must match the
    /// offsets in that file.
    struct exception_frame {
        u32 interrupted_stack;
        u32 gpr0;
        u32 exception;
        u32 cr;
        u32 lr;
        u32 xer;
        u32 gpr2;
        u32 gpr3;
        u32 gpr4;
        u32 gpr5;
        u32 gpr6;
        u32 gpr7;
        u32 gpr8;
        u32 gpr9;
        u32 gpr10;
        u32 gpr11;
        u32 gpr12;
        u32 reserved[3];
    };

    inline constexpr u32 exception_frame_size = 80;

    static_assert(sizeof(exception_frame) == exception_frame_size);
    static_assert(alignof(exception_frame) == 4);
} // namespace astia::arch::ppc
