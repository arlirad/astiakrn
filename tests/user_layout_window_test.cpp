// One port's user layout, checked for the invariant src/dl relies on: the
// dynamic-image window must be ascending, otherwise every PT_INTERP exec
// fails with ENOEXEC (astiakrn#1274).
//
// The build selects the port:
//   ASTIA_USER_LAYOUT_HEADER   the port's policy header
//   ASTIA_USER_LAYOUT_POLICY   that port's policy type
//   ASTIA_USER_LAYOUT_INVERTED (optional) the port's inversion is known and
//                              tracked elsewhere; pin it so fixing the layout
//                              without updating this test fails loudly

#include "support/test.hpp"

#include ASTIA_USER_LAYOUT_HEADER

namespace {
    using namespace astia;
    using policy = ASTIA_USER_LAYOUT_POLICY;

    // The same rule include/astia/proc/user_layout.hpp applies: a port with a
    // dedicated dynamic-image window uses it, every other port hands dl the
    // range [mmap_top, tls_base).
    template <typename Policy>
    concept has_dedicated_window = requires {
        Policy::dynamic_image_first;
        Policy::dynamic_image_last;
    };

    template <typename Policy>
    constexpr u64 window_low() {
        if constexpr (has_dedicated_window<Policy>)
            return Policy::dynamic_image_first;
        else
            return Policy::mmap_top;
    }

    template <typename Policy>
    constexpr u64 window_high() {
        if constexpr (has_dedicated_window<Policy>)
            return Policy::dynamic_image_last;
        else
            return Policy::tls_base;
    }

    constexpr u64 window_start = window_low<policy>();
    constexpr u64 window_end   = window_high<policy>();

#if defined(ASTIA_USER_LAYOUT_INVERTED)
    // The dynamic-image window is inverted on this port and the layout needs a
    // redesign, not a swap; the ppc issue tracks it.
    ASTIA_TEST(user_layout_dynamic_image_window_is_known_inverted) {
        ASTIA_CHECK(window_start > window_end);
    }
#else
    ASTIA_TEST(user_layout_dynamic_image_window_ascends) {
        ASTIA_CHECK(window_start < window_end);
    }
#endif

    ASTIA_TEST(user_layout_windows_stay_inside_the_address_space) {
        ASTIA_CHECK(policy::image_base < policy::address_limit);
        ASTIA_CHECK(policy::mmap_top < policy::address_limit);
        ASTIA_CHECK(policy::tls_base < policy::address_limit);
        ASTIA_CHECK(window_end <= policy::address_limit);
    }
} // namespace
