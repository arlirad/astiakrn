#include <astia/proc/user_layout_constants.hpp>

#include "../include/arch/ppc/astia/arch/user_layout.hpp"
#include "support/test.hpp"

namespace {
    using namespace astia;
    using policy = arch::ppc::user_layout_policy;

    constexpr u64 stack_bytes =
        policy::stack_top / 2 < 8 * 1024 * 1024 ? policy::stack_top / 2 : 8 * 1024 * 1024;
    constexpr u64 stack_base = policy::stack_top - stack_bytes;

    ASTIA_TEST(ppc_user_layout_dynamic_window_ascends) {
        // src/dl builds its allocator from [mmap_top, tls_base); it must be
        // ascending and at least 8 MiB to keep the 2 MiB image alignment
        // (astiakrn#1297).
        ASTIA_CHECK(policy::mmap_top < policy::tls_base);
        ASTIA_CHECK(policy::tls_base - policy::mmap_top >= 8 * 1024 * 1024);
        ASTIA_CHECK(policy::tls_base < policy::stack_top);
    }

    ASTIA_TEST(ppc_user_layout_windows_are_disjoint) {
        // src/dl never consults process VMAs, so the stack window must stay
        // clear of its range, and the TLS payload must clear the stack too.
        ASTIA_CHECK(stack_base >= policy::tls_base);
        ASTIA_CHECK(policy::tls_base - proc::user_dso_tls_reserve >=
                    policy::process_tls_first);

        // The ring slots are mapped directly, so the whole window must sit
        // above the stack and inside the address space.
        ASTIA_CHECK(policy::stack_top <= policy::ring_base);
        ASTIA_CHECK(policy::ring_base + static_cast<u64>(policy::max_ring_slots) *
                                            policy::ring_slot_span <=
                    policy::address_limit);

        // Per-thread TLS slots are placed downward from process_tls_first
        // and must stay above the lower user window.
        ASTIA_CHECK(policy::process_tls_first -
                        static_cast<u64>(resource_limits::policy::threads_per_process) *
                            policy::process_tls_stride >=
                    policy::tls_arena_lower_bound);
    }
} // namespace
