#pragma once

#include <astia/common.hpp>

// Arch-independent user address-space constants.  They live apart from the
// policy binding in <astia/proc/user_layout.hpp> so a test or tool can use
// the real values without selecting an architecture (two arch policies
// cannot coexist in one translation unit).
namespace astia::proc {
    inline constexpr u64 user_stack_default_bytes     = 256_kib;
    inline constexpr u64 thread_stack_alignment_bytes = 16;
    inline constexpr u64 thread_stack_alignment_mask  = thread_stack_alignment_bytes - 1;

    /// Space reserved below the payload's static TLS block for the static TLS
    /// blocks of interpreted shared objects.
    inline constexpr u64 user_dso_tls_reserve = 64_kib;

    /// Main-thread stack address-space ceiling for a given stack top: half
    /// the stack window, capped at 8 MiB, so a port with a small user address
    /// limit (such as the ARMv7 A10 layout) still leaves room above the
    /// stack.
    constexpr u64 user_stack_limit(u64 stack_top) {
        return stack_top / 2 < 8_mib ? stack_top / 2 : 8_mib;
    }
} // namespace astia::proc
