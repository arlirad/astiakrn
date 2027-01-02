#include <astia/arch/page_map.hpp>

#include "page_map_arena.hpp"
#include "page_map_policy.hpp"
#include "test.hpp"

namespace {
    using astia::arch::page_flags;
    using astia::arch::page_map;
    namespace policy = astia::arch::aarch64::page_map_policy;

    astia::usz available_tables() {
        return astia::arch::aarch64::page_table_arena_available();
    }

    constexpr page_flags normal_rw    = page_flags::present | page_flags::writable;
    constexpr page_flags normal_rw_nx = normal_rw | page_flags::no_execute;
    constexpr page_flags device_rw    = normal_rw | page_flags::device;

    constexpr astia::u64 attr_index(astia::u64 bits) {
        return (bits >> 2) & 0x7;
    }
} // namespace

ASTIA_TEST(aarch64_policy_ram_defaults_to_normal_wbwa) {
    const astia::u64 bits = policy::leaf_attributes(normal_rw_nx, true);

    ASTIA_CHECK(policy::mair_device_ngnre == 0x04);
    ASTIA_CHECK(policy::mair_normal_wbwa == 0xff);
    ASTIA_CHECK(policy::mair_value == 0x00000000aa44ff04ULL);
    ASTIA_CHECK(attr_index(bits) == 1);
    ASTIA_CHECK((bits & policy::descriptor_valid) != 0);
    ASTIA_CHECK((bits & policy::descriptor_af) != 0);
    ASTIA_CHECK((bits & policy::descriptor_ap_ro) == 0);
    ASTIA_CHECK((bits & policy::descriptor_pxn) != 0);
    ASTIA_CHECK((bits & policy::descriptor_uxn) != 0);
    ASTIA_CHECK((bits & policy::descriptor_sh_inner) == policy::descriptor_sh_inner);
}

ASTIA_TEST(aarch64_policy_pl011_is_device_ngnre_and_non_executable) {
    const astia::u64 bits = policy::leaf_attributes(device_rw, true);

    ASTIA_CHECK(attr_index(bits) == 0);
    ASTIA_CHECK((bits & policy::descriptor_valid) != 0);
    ASTIA_CHECK((bits & policy::descriptor_af) != 0);
    ASTIA_CHECK((bits & policy::descriptor_ap_ro) == 0);
    ASTIA_CHECK((bits & policy::descriptor_pxn) != 0);
    ASTIA_CHECK((bits & policy::descriptor_uxn) != 0);
    ASTIA_CHECK((bits & policy::descriptor_sh_inner) == 0);
}

ASTIA_TEST(aarch64_policy_execute_permission_and_cache_flags) {
    const astia::u64 executable = policy::leaf_attributes(normal_rw, true);

    ASTIA_CHECK((executable & policy::descriptor_pxn) == 0);
    ASTIA_CHECK((executable & policy::descriptor_uxn) != 0);

    const astia::u64 read_only = policy::leaf_attributes(page_flags::present, true);

    ASTIA_CHECK((read_only & policy::descriptor_ap_ro) != 0);

    const astia::u64 non_cacheable =
        policy::leaf_attributes(normal_rw | page_flags::cache_disable, true);

    ASTIA_CHECK(attr_index(non_cacheable) == 2);

    const astia::u64 write_through =
        policy::leaf_attributes(normal_rw | page_flags::write_through, true);

    ASTIA_CHECK(attr_index(write_through) == 3);
}

ASTIA_TEST(aarch64_page_map_identity_round_trip) {
    auto map = page_map::create();

    ASTIA_CHECK(map.valid());

    constexpr astia::u64 ram   = 0x40000000ULL;
    constexpr astia::u64 code  = 0x40400000ULL;
    constexpr astia::u64 pl011 = 0x09000000ULL;

    ASTIA_CHECK(map.map(ram, ram, 512, (normal_rw_nx) | page_flags::large));
    ASTIA_CHECK(map.map(code, code, 1, normal_rw));
    ASTIA_CHECK(map.map(pl011, pl011, 1, device_rw));

    ASTIA_CHECK(map.translate(ram) == ram);
    ASTIA_CHECK(map.translate(code) == code);
    ASTIA_CHECK(map.translate(pl011) == pl011);
    ASTIA_CHECK(map.writable(pl011));
    ASTIA_CHECK(!map.executable(pl011));
    ASTIA_CHECK(map.executable(code));
    ASTIA_CHECK(!map.user_accessible(code));
}

ASTIA_TEST(aarch64_page_map_rejects_alignment_and_bounds) {
    auto map = page_map::create();

    ASTIA_CHECK(map.valid());

    ASTIA_CHECK(!map.map(0x1001, 0x2000, 1, normal_rw));
    ASTIA_CHECK(!map.map(0x2000, 0x1001, 1, normal_rw));
    ASTIA_CHECK(!map.map(1ULL << 48, 0x1000, 1, normal_rw));
    ASTIA_CHECK(!map.map(0x1000, 1ULL << 40, 1, normal_rw));
    ASTIA_CHECK(!map.map(0x1000, 0x200000, 512, (normal_rw) | page_flags::large));
    ASTIA_CHECK(!map.map(0x200000, 0x1000, 512, (normal_rw) | page_flags::large));
}

ASTIA_TEST(aarch64_page_map_base_page_split_and_unmap) {
    auto map = page_map::create();

    ASTIA_CHECK(map.valid());

    constexpr astia::u64 base = 0x600000ULL;

    ASTIA_CHECK(map.map(base, base, 512, (normal_rw_nx) | page_flags::large));
    ASTIA_CHECK(map.map(base + 0x1000, 0x800000, 1, normal_rw));

    ASTIA_CHECK(map.translate(base) == base);
    ASTIA_CHECK(map.translate(base + 0x1000) == 0x800000);
    ASTIA_CHECK(map.translate(base + 0x2000) == base + 0x2000);

    ASTIA_CHECK(map.unmap(base + 0x1000));
    ASTIA_CHECK(map.translate(base + 0x1000) == page_map::invalid);
    ASTIA_CHECK(!map.unmap(base + 0x1000));
}

ASTIA_TEST(aarch64_page_map_unmap_removes_2m_block) {
    auto map = page_map::create();

    ASTIA_CHECK(map.valid());

    constexpr astia::u64 base = 0x40000000ULL;

    ASTIA_CHECK(map.map(base, base, 512, (normal_rw_nx) | page_flags::large));
    ASTIA_CHECK(map.translate(base + 0x1000) == base + 0x1000);

    ASTIA_CHECK(map.unmap(base));
    ASTIA_CHECK(map.translate(base) == page_map::invalid);
    ASTIA_CHECK(map.translate(base + 0x1000) == page_map::invalid);
}

ASTIA_TEST(aarch64_page_map_unmap_splits_2m_block) {
    auto map = page_map::create();

    ASTIA_CHECK(map.valid());

    constexpr astia::u64 base = 0x40000000ULL;

    ASTIA_CHECK(map.map(base, base, 512, (normal_rw_nx) | page_flags::large));

    ASTIA_CHECK(map.unmap(base + 0x1000));
    ASTIA_CHECK(map.translate(base) == base);
    ASTIA_CHECK(map.translate(base + 0x1000) == page_map::invalid);
    ASTIA_CHECK(map.translate(base + 0x2000) == base + 0x2000);
}

ASTIA_TEST(aarch64_page_map_unmap_returns_empty_tables) {
    const astia::usz baseline = available_tables();

    {
        auto map = page_map::create();

        ASTIA_CHECK(map.valid());
        ASTIA_CHECK(available_tables() == baseline - 1);

        constexpr astia::u64 virt = 0x0000400000000000ULL;
        constexpr astia::u64 phys = 0x40000000ULL;

        ASTIA_CHECK(map.map(virt, phys, 1, normal_rw));
        ASTIA_CHECK(available_tables() == baseline - 4);

        ASTIA_CHECK(map.map(virt + 0x1000, phys + 0x1000, 1, normal_rw));
        ASTIA_CHECK(available_tables() == baseline - 4);

        ASTIA_CHECK(map.unmap(virt));
        ASTIA_CHECK(available_tables() == baseline - 4);
        ASTIA_CHECK(map.unmap(virt + 0x1000));
        ASTIA_CHECK(available_tables() == baseline - 1);

        ASTIA_CHECK(map.map(virt, phys, 1, normal_rw));
        ASTIA_CHECK(available_tables() == baseline - 4);
        ASTIA_CHECK(map.unmap(virt));
        ASTIA_CHECK(available_tables() == baseline - 1);
    }

    ASTIA_CHECK(available_tables() == baseline);
}

ASTIA_TEST(aarch64_kernel_map_routes_high_half_to_ttbr1) {
    astia::arch::set_kernel_direct_map(0, 0);

    *astia::arch::kernel_page_map()   = page_map{};
    *astia::arch::kernel_direct_map() = page_map{};

    *astia::arch::kernel_page_map()   = page_map::create();
    *astia::arch::kernel_direct_map() = page_map::create();

    ASTIA_CHECK(astia::arch::kernel_page_map()->valid());
    ASTIA_CHECK(astia::arch::kernel_direct_map()->valid());

    constexpr astia::u64 virt = policy::high_virtual_base + 0x200000;
    constexpr astia::u64 phys = 0x80000000ULL;

    astia::arch::set_kernel_direct_map(astia::arch::kernel_direct_map()->root(), 0);

    ASTIA_CHECK(astia::arch::kernel_page_map()->map(virt, phys, 1, normal_rw_nx));
    ASTIA_CHECK(astia::arch::kernel_page_map()->translate(virt) == phys);
    ASTIA_CHECK(astia::arch::kernel_direct_map()->translate(virt) == phys);

    astia::arch::set_kernel_direct_map(0, 0);

    *astia::arch::kernel_page_map()   = page_map{};
    *astia::arch::kernel_direct_map() = page_map{};
}

ASTIA_TEST(aarch64_page_map_unmap_releases_every_level) {
    const astia::usz     baseline = available_tables();
    constexpr astia::usz pages    = 4;

    auto map = page_map::create();

    ASTIA_CHECK(map.valid());

    constexpr astia::u64 base = 0x0000400000000000ULL;
    constexpr astia::u64 phys = 0x40000000ULL;

    for (astia::usz page = 0; page < pages; ++page) {
        const astia::u64 virt = base + page * policy::block_size_2m;

        ASTIA_CHECK(map.map(virt, phys + page * policy::page_size, 1, normal_rw));
    }

    ASTIA_CHECK(available_tables() == baseline - (3 + pages));

    for (astia::usz page = 0; page < pages; ++page) {
        const astia::u64 virt = base + page * policy::block_size_2m;

        ASTIA_CHECK(map.unmap(virt));
    }

    ASTIA_CHECK(available_tables() == baseline - 1);
}

ASTIA_TEST(aarch64_page_map_unmap_churn_reclaims_tables) {
    const astia::usz baseline = available_tables();

    auto map = page_map::create();

    ASTIA_CHECK(map.valid());

    constexpr astia::u64 base = 0x0000400000000000ULL;
    constexpr astia::u64 phys = 0x40000000ULL;

    for (astia::usz cycle = 0; cycle < 600; ++cycle) {
        const astia::u64 virt = base + cycle * policy::block_size_2m;

        ASTIA_CHECK(map.map(virt, phys, 1, normal_rw));
        ASTIA_CHECK(available_tables() == baseline - 4);
        ASTIA_CHECK(map.unmap(virt));
        ASTIA_CHECK(available_tables() == baseline - 1);
    }
}

ASTIA_TEST(aarch64_page_map_unmap_reclaims_split_table) {
    const astia::usz baseline = available_tables();

    auto map = page_map::create();

    ASTIA_CHECK(map.valid());

    constexpr astia::u64 base = 0x600000ULL;

    ASTIA_CHECK(map.map(base, base, 512, (normal_rw_nx) | page_flags::large));
    ASTIA_CHECK(map.map(base + 0x1000, 0x800000, 1, normal_rw));
    ASTIA_CHECK(available_tables() == baseline - 4);

    for (astia::usz page = 0; page < policy::table_entries; ++page) {
        ASTIA_CHECK(map.unmap(base + page * policy::page_size));
    }

    ASTIA_CHECK(available_tables() == baseline - 1);
    ASTIA_CHECK(map.translate(base) == page_map::invalid);
}

ASTIA_TEST(aarch64_page_map_teardown_returns_cloned_tables) {
    const astia::usz baseline = available_tables();

    {
        auto parent = page_map::create();

        ASTIA_CHECK(parent.valid());

        constexpr astia::u64 virt = 0x0000400000000000ULL;
        constexpr astia::u64 phys = 0x40000000ULL;

        ASTIA_CHECK(parent.map(virt, phys, 1, normal_rw));
        ASTIA_CHECK(available_tables() == baseline - 4);

        {
            auto child = page_map::create(&parent);

            ASTIA_CHECK(child.valid());
            ASTIA_CHECK(child.translate(virt) == phys);
            ASTIA_CHECK(available_tables() == baseline - 8);
        }

        ASTIA_CHECK(available_tables() == baseline - 4);
    }

    ASTIA_CHECK(available_tables() == baseline);
}

ASTIA_TEST(aarch64_page_map_arena_is_bounded) {
    const astia::usz baseline = available_tables();

    {
        page_map   held[policy::table_capacity + 1];
        astia::usz created = 0;

        for (; created <= policy::table_capacity; ++created) {
            held[created] = page_map::create();

            if (!held[created].valid())
                break;
        }

        ASTIA_CHECK(created == baseline);
        ASTIA_CHECK(created <= policy::table_capacity);
        ASTIA_CHECK(available_tables() == 0);
    }

    ASTIA_CHECK(available_tables() == baseline);
}
