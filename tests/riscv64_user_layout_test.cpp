#include <astia/proc/user_layout_constants.hpp>
#include <astia/resource_limits.hpp>

#include "../include/arch/riscv64/astia/arch/user_layout.hpp"
#include "support/test.hpp"

// Pin the riscv64 user windows.  Sv39 puts user space in the high half, and
// src/dl/dl.cpp builds its allocator from [mmap_top, tls_base): an inverted
// pair makes every dynamic-image reservation fail, so every PT_INTERP exec
// returns ENOEXEC (astiakrn#1274).  These checks are the static guard for
// that class: exact values first, then ordering and disjointness.
namespace {
    using namespace astia;

    using policy = arch::riscv64::user_layout_policy;

    constexpr u64 tls_reserve = proc::user_dso_tls_reserve;
    constexpr u64 stack_bytes = proc::user_stack_limit(policy::stack_top);

    /// Main-thread stack window.
    constexpr u64 stack_base = policy::stack_top - stack_bytes;

    /// Static TLS payload laid out downwards from `tls_base`.
    constexpr u64 tls_payload_base = policy::tls_base - tls_reserve;

    /// Dynamic-image allocator range (see src/dl/dl.cpp).
    constexpr u64 image_window_base = policy::mmap_top;
    constexpr u64 image_window_top  = policy::tls_base;

    constexpr u32 tls_slots  = resource_limits::policy::threads_per_process;
    constexpr u32 ring_slots = resource_limits::abi::aio_ring_slots;

    constexpr u64 ring_window_top =
        policy::ring_base + static_cast<u64>(ring_slots) * policy::ring_slot_span;

    /// Lowest slot the arena hands out in the nominal case.
    constexpr u64 tls_arena_base =
        policy::process_tls_first -
        static_cast<u64>(tls_slots) * policy::process_tls_stride;

    // The dynamic-image window must be non-empty in every build, not just in
    // the test bodies.
    static_assert(image_window_base < image_window_top,
                  "the dynamic-image window [mmap_top, tls_base) is inverted");
    static_assert(policy::mmap_top < policy::stack_top,
                  "the mmap ceiling must stay below the main stack");
    static_assert(image_window_top <= stack_base,
                  "the dynamic-image window reaches the main stack");
    static_assert(tls_arena_base > policy::image_base,
                  "the TLS slot arena reaches the user image");

    ASTIA_TEST(riscv64_user_layout_matches_the_pinned_windows) {
        ASTIA_CHECK(policy::virtual_address_bits == 39);
        ASTIA_CHECK(policy::image_base == 0xFFFFFFC000000000ull);
        ASTIA_CHECK(policy::address_limit == 0xFFFFFFC080000000ull);
        ASTIA_CHECK(policy::mmap_top == 0xFFFFFFC030000000ull);
        ASTIA_CHECK(policy::tls_base == 0xFFFFFFC040000000ull);
        ASTIA_CHECK(policy::stack_top == 0xFFFFFFC060000000ull);
        ASTIA_CHECK(policy::process_tls_first == 0xFFFFFFC010000000ull);
        ASTIA_CHECK(policy::process_tls_stride == 0x00100000ull);
        ASTIA_CHECK(policy::ring_base == 0xFFFFFFC070000000ull);
        ASTIA_CHECK(policy::ring_slot_span == 0x00010000ull);
    }

    ASTIA_TEST(riscv64_user_layout_windows_are_ordered_and_disjoint) {
        // The process TLS slots, the mmap arena, the dynamic-image window and
        // the TLS payload ascend without overlapping.
        ASTIA_CHECK(tls_arena_base > policy::image_base);
        ASTIA_CHECK(policy::process_tls_first < policy::mmap_top);
        ASTIA_CHECK(policy::mmap_top < policy::tls_base);
        ASTIA_CHECK(policy::tls_base <= tls_payload_base + tls_reserve);
        ASTIA_CHECK(tls_payload_base >= policy::mmap_top);

        // The dynamic-image range is non-empty and clear of the stack.
        ASTIA_CHECK(image_window_base < image_window_top);
        ASTIA_CHECK(image_window_top <= stack_base);
        ASTIA_CHECK(policy::tls_base + tls_reserve <= policy::stack_top);

        // Stack, AIO ring and the address limit.
        ASTIA_CHECK(policy::stack_top < policy::ring_base);
        ASTIA_CHECK(ring_window_top <= policy::address_limit);
        ASTIA_CHECK(policy::ring_base % policy::ring_slot_span == 0);
    }

    ASTIA_TEST(riscv64_user_layout_canonical_addresses) {
        ASTIA_CHECK(policy::is_canonical(0));
        ASTIA_CHECK(policy::is_canonical(policy::image_base));
        ASTIA_CHECK(policy::is_canonical(policy::address_limit - 1));
        ASTIA_CHECK(policy::is_canonical(0xffffffffffffffffull));
        ASTIA_CHECK(!policy::is_canonical(0x0000004000000000ull));
        ASTIA_CHECK(!policy::is_canonical(0x0000008000000000ull));
    }
} // namespace
