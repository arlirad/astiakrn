#pragma once

#if defined(__x86_64__)
#include <astia/arch/x86_64/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = x86_64::user_layout_policy;
}
#elif defined(__aarch64__)
#include <astia/arch/aarch64/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = aarch64::user_layout_policy;
}
#elif defined(__sparc__)
#include <astia/arch/sparc/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = sparc::user_layout_policy;
}
#elif defined(__i386__)
#include <astia/arch/i686/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = i686::user_layout_policy;
}
#elif defined(__arm__)
#include <astia/arch/armv7/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = armv7::user_layout_policy;
}
#elif defined(__powerpc64__)
#include <astia/arch/ppc64/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = ppc64::user_layout_policy;
}
#else
#error "Unsupported architecture: no user-layout policy is available"
#endif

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
