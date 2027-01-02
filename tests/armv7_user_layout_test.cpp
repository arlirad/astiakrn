#include <astia/proc/user_layout.hpp>

#include "../include/astia/arch/armv7/user_layout.hpp"
#include "support/test.hpp"

namespace {
    using astia::u64;
    using policy = astia::arch::armv7::user_layout_policy;

    constexpr u64 page_size = 4096;
    constexpr u64 reserve   = 64 * 1024;
    constexpr u64 mapping_bytes =
        reserve + ((policy::process_tls_stride - reserve) / page_size) * page_size;

    ASTIA_TEST(armv7_virt_layout_supports_64_tls_slots) {
        constexpr u64 capacity =
            (policy::process_tls_first - policy::stack_top) / mapping_bytes;

        ASTIA_CHECK(capacity >= 64);
        ASTIA_CHECK(policy::process_tls_first - 64 * mapping_bytes >=
                    policy::tls_arena_lower_bound);
        ASTIA_CHECK(policy::process_tls_first + mapping_bytes <= policy::mmap_top);
        ASTIA_CHECK(policy::mmap_top < policy::tls_base);
        ASTIA_CHECK(policy::tls_base < policy::ring_base);
        ASTIA_CHECK(policy::ring_base + static_cast<u64>(policy::max_ring_slots) *
                                            policy::ring_slot_span <=
                    policy::address_limit);
    }

    ASTIA_TEST(armv7_virt_layout_fits_below_kernel_window) {
        ASTIA_CHECK(policy::kernel_window_base == 0x08000000ull);
        ASTIA_CHECK(policy::address_limit == policy::kernel_window_base);
        ASTIA_CHECK(policy::ring_base + static_cast<u64>(policy::max_ring_slots) *
                                            policy::ring_slot_span <=
                    policy::address_limit);
    }

    ASTIA_TEST(armv7_virt_reserves_full_pcie_and_direct_map) {
        ASTIA_CHECK(policy::shared_pcie_base == 0x30000000ull);
        ASTIA_CHECK(policy::shared_pcie_end == 0x40000000ull);
        ASTIA_CHECK(policy::shared_ram_base == 0x40000000ull);
        ASTIA_CHECK(policy::shared_ram_end == 0x80000000ull);
    }
} // namespace
