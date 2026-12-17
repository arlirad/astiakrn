#pragma once

#include <astia/common.hpp>

// Book E (e500) exception frame built by src/arch/ppc/vectors.S.  It lives in
// the generic include tree so both the bring-up stage and the generic kernel
// overlay describe the same layout.

namespace astia::arch::ppc {
    /// Register image built by vectors.S.  Field order and size must match the
    /// offsets in that file.
    ///
    /// The first two words are the PowerPC linkage area: a callee stores its
    /// caller's LR at offset 4 of the caller's frame, so the dispatcher call
    /// from the common path writes there.  SRR0/SRR1 are copied into the frame
    /// because a preempted thread may switch away inside the handler and must
    /// resume with its own return state, not whichever thread ran meanwhile.
    struct exception_frame {
        u32 link[2]; ///< 0 back chain, 4 callee LR save.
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
        u32 srr0;
        u32 srr1;
        u32 ctr;
        u32 gpr13; ///< ppc32 thread pointer (TLS).
        u32 reserved[1];
    };

    inline constexpr u32 exception_frame_size = 96;

    static_assert(sizeof(exception_frame) == exception_frame_size);
    static_assert(alignof(exception_frame) == 4);
} // namespace astia::arch::ppc
