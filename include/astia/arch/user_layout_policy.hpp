#pragma once

#include <astia/common.hpp>

// Stack-residency policy helper.
//
// It lives in its own header because some ports (ppc32, riscv32, mips) place
// their <astia/arch/user_layout.hpp> earlier on the include path, shadowing
// the generic one; a helper defined there would be invisible to them.
namespace astia::arch {
    /// Whether a port's kernel can touch a user stack page while faults are
    /// disabled (a SPARC register-window spill, for example).  Such a port
    /// declares `inline static constexpr bool stack_must_be_resident = true;`
    /// in its user_layout_policy and the process layer backs the stack before
    /// the thread runs.  Policies that do not declare the member keep
    /// demand-paged stack growth, so ports can adopt the flag independently.
    namespace detail {
        template <bool>
        struct policy_flag {};
    } // namespace detail

    template <typename Policy>
    constexpr bool stack_must_be_resident() {
        // A template argument must be a constant expression, so an absent or
        // non-constexpr member defaults to false instead of a hard error.
        if constexpr (requires {
                          typename detail::policy_flag<Policy::stack_must_be_resident>;
                      })
            return Policy::stack_must_be_resident;
        else
            return false;
    }
} // namespace astia::arch
