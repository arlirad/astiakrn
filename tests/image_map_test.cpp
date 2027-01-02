#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "arena.hpp"
#include "test.hpp"
#include "x86_64/boot/image_map.hpp"

namespace {
    using astia::arch::page_flags;
    using astia::arch::page_map;
    using astia::arch::x86_64::kernel_image_data_flags;
    using astia::arch::x86_64::kernel_image_rodata_flags;
    using astia::arch::x86_64::kernel_image_segment;
    using astia::arch::x86_64::kernel_image_table_flags;
    using astia::arch::x86_64::kernel_image_text_flags;
    using astia::arch::x86_64::map_kernel_image_segments;
    using astia::arch::x86_64::protect_kernel_image_direct_map;

    constexpr page_flags rw = page_flags::present | page_flags::writable;

    page_map make_map() {
        astia_test::map_arena();

        static bool ready = false;
        if (!ready) {
            astia::mm::memory_map map;

            map.add(astia_test::arena_base, astia_test::arena_size,
                    astia::mm::memory_type::usable);
            astia::mm::kernel_frames().init(map);

            ready = true;
        }

        return page_map::create();
    }

    astia::u64 leaf_entry(astia::paddr_t root, astia::vaddr_t virt) {
        constexpr astia::u64 present      = 1ull << 0;
        constexpr astia::u64 huge         = 1ull << 7;
        constexpr astia::u64 address_mask = 0x000FFFFFFFFFF000ull;

        auto table = reinterpret_cast<const astia::u64*>(root);

        astia::u64 entry = table[(virt >> 39) & 0x1ff];

        if ((entry & present) == 0)
            return 0;

        table = reinterpret_cast<const astia::u64*>(entry & address_mask);
        entry = table[(virt >> 30) & 0x1ff];

        if ((entry & present) == 0)
            return 0;

        if ((entry & huge) != 0)
            return entry;

        table = reinterpret_cast<const astia::u64*>(entry & address_mask);
        entry = table[(virt >> 21) & 0x1ff];

        if ((entry & present) == 0)
            return 0;

        if ((entry & huge) != 0)
            return entry;

        table = reinterpret_cast<const astia::u64*>(entry & address_mask);

        return table[(virt >> 12) & 0x1ff];
    }

    void check_entry(astia::u64 entry, bool writable, bool executable) {
        constexpr astia::u64 present      = 1ull << 0;
        constexpr astia::u64 writable_bit = 1ull << 1;
        constexpr astia::u64 nx_bit       = 1ull << 63;

        ASTIA_CHECK((entry & present) != 0);
        ASTIA_CHECK(((entry & writable_bit) != 0) == writable);
        ASTIA_CHECK(((entry & nx_bit) != 0) == !executable);
    }
} // namespace

ASTIA_TEST(kernel_image_segments_map_wx_permissions) {
    auto             pm   = make_map();
    const astia::u64 phys = astia_test::arena_base + 0x100000;

    const kernel_image_segment segments[] = {
        {phys, 0x2000, kernel_image_text_flags},
        {phys + 0x2000, 0x1000, kernel_image_rodata_flags},
        {phys + 0x3000, 0x1000, kernel_image_table_flags},
        {phys + 0x4000, 0x2000, kernel_image_data_flags},
    };

    ASTIA_CHECK(map_kernel_image_segments(pm, astia::arch::image_base, segments, 4));

    check_entry(leaf_entry(pm.root(), astia::arch::image_base + phys), false, true);
    check_entry(leaf_entry(pm.root(), astia::arch::image_base + phys + 0x1000), false,
                true);
    check_entry(leaf_entry(pm.root(), astia::arch::image_base + phys + 0x2000), false,
                false);
    check_entry(leaf_entry(pm.root(), astia::arch::image_base + phys + 0x3000), true,
                false);
    check_entry(leaf_entry(pm.root(), astia::arch::image_base + phys + 0x4000), true,
                false);
    check_entry(leaf_entry(pm.root(), astia::arch::image_base + phys + 0x5fff), true,
                false);

    ASTIA_CHECK(pm.translate(astia::arch::image_base + phys + 0x123) == phys + 0x123);
}

ASTIA_TEST(kernel_image_direct_map_alias_carries_the_segment_permissions) {
    auto             pm   = make_map();
    const astia::u64 phys = astia_test::arena_base + 0x200000;

    ASTIA_CHECK(
        pm.map(astia::arch::kernel_base + phys, phys, 512, (rw) | page_flags::large));
    ASTIA_CHECK(pm.map(astia::arch::kernel_base + phys + 0x200000, phys + 0x200000, 512,
                       (rw) | page_flags::large));

    const kernel_image_segment segments[] = {
        {phys + 0x1000, 0x1000, kernel_image_text_flags},
        {phys + 0x2000, 0x1000, kernel_image_rodata_flags},
        {phys + 0x3000, 0x1000, kernel_image_table_flags},
        {phys + 0x4000, 0x1000, kernel_image_data_flags},
    };

    ASTIA_CHECK(
        protect_kernel_image_direct_map(pm, astia::arch::kernel_base, segments, 4));

    check_entry(leaf_entry(pm.root(), astia::arch::kernel_base + phys + 0x1000), false,
                true);
    check_entry(leaf_entry(pm.root(), astia::arch::kernel_base + phys + 0x2000), false,
                false);
    check_entry(leaf_entry(pm.root(), astia::arch::kernel_base + phys + 0x3000), true,
                false);
    check_entry(leaf_entry(pm.root(), astia::arch::kernel_base + phys + 0x4000), true,
                false);

    check_entry(leaf_entry(pm.root(), astia::arch::kernel_base + phys), true, true);
    check_entry(leaf_entry(pm.root(), astia::arch::kernel_base + phys + 0x5000), true,
                true);
    check_entry(leaf_entry(pm.root(), astia::arch::kernel_base + phys + 0x200000), true,
                true);

    ASTIA_CHECK(pm.translate(astia::arch::kernel_base + phys + 0x321) == phys + 0x321);
}

ASTIA_TEST(kernel_image_mapping_rejects_unaligned_spans) {
    auto             pm   = make_map();
    const astia::u64 phys = astia_test::arena_base + 0x100000;

    const kernel_image_segment unaligned[] = {
        {phys + 1, 0x1000, kernel_image_text_flags},
    };

    ASTIA_CHECK(!map_kernel_image_segments(pm, astia::arch::image_base, unaligned, 1));
    ASTIA_CHECK(
        !protect_kernel_image_direct_map(pm, astia::arch::kernel_base, unaligned, 1));
    ASTIA_CHECK(
        !protect_kernel_image_direct_map(pm, astia::arch::kernel_base, nullptr, 1));
}
