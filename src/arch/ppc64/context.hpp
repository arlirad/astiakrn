#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// Saved ppc64 kernel context.  The layout is shared with context.S:
    ///
    ///   0 r1, 8 r2, 16 r13, 24..168 r14..r31, 168 lr, 176 cr.
    struct context {
        static constexpr u32 saved_gpr_first = 14;
        static constexpr u32 saved_gpr_count = 18;
        static constexpr u32 register_count  = 3 + saved_gpr_count + 2;

        u64  registers[register_count]{};
        bool used = false;
    };

    extern "C" void astia_ppc64_context_start();
    extern "C" void astia_ppc64_user_bootstrap();
} // namespace astia::arch
