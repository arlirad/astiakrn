#pragma once

#include <astia/common.hpp>

namespace astia::arch::ppc64 {
    /// Interrupt-time register frame.  The ppc64 generic entry saves the
    /// volatile GPRs plus the Book3S interrupt SPRs; the generic panic and
    /// signal paths only read it.
    struct exception_frame {
        u64 gpr[32];
        u64 srr0;
        u64 srr1;
        u64 dar;
        u64 dsisr;
        u64 cr;
        u64 xer;
        u64 lr;
        u64 ctr;
        u64 vector;
    };

    inline constexpr u64 exception_frame_size = sizeof(exception_frame);
} // namespace astia::arch::ppc64
