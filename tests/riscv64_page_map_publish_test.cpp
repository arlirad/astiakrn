// Host test for Sv39 top-level kernel-entry publication.

#include <astia/arch/page_map.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "support/arena.hpp"
#include "support/test.hpp"

namespace {
    using astia::arch::page_flags;
    using astia::arch::page_map;

    constexpr page_flags     rw             = page_flags::present | page_flags::writable;
    constexpr astia::usz     kernel_slot    = 2;
    constexpr astia::vaddr_t kernel_window  = 0x80000000ull;
    constexpr astia::vaddr_t private_window = 0xffffffc000000000ull;

    page_map make_map(const page_map* parent = nullptr) {
        astia_test::map_arena();

        static bool ready = false;
        if (!ready) {
            astia::mm::memory_map map;

            map.add(astia_test::arena_base, astia_test::arena_size,
                    astia::mm::memory_type::usable);
            astia::mm::kernel_frames().init(map);

            ready = true;
        }

        return page_map::create(parent);
    }

    const astia::u64* root_entries(const page_map& map) {
        return reinterpret_cast<const astia::u64*>(map.root());
    }
} // namespace

ASTIA_TEST(riscv64_page_map_publishes_new_kernel_table) {
    auto parent = make_map();

    ASTIA_CHECK(parent.valid());

    auto child = page_map::create(&parent);

    ASTIA_CHECK(child.valid());

    const astia::vaddr_t virt  = kernel_window + 0x1000;
    const astia::vaddr_t virt2 = virt + 0x1000;
    const astia::paddr_t phys  = 0x200000;
    const astia::paddr_t phys2 = phys + 0x1000;

    ASTIA_CHECK(root_entries(child)[kernel_slot] == 0);
    ASTIA_CHECK(child.translate(virt) == page_map::invalid);
    ASTIA_CHECK(parent.map_4k(virt, phys, rw));
    ASTIA_CHECK(root_entries(child)[kernel_slot] == root_entries(parent)[kernel_slot]);
    ASTIA_CHECK(child.translate(virt) == phys);
    ASTIA_CHECK(parent.map_4k(virt2, phys2, rw));
    ASTIA_CHECK(child.translate(virt2) == phys2);
}

ASTIA_TEST(riscv64_page_map_unmap_reaches_children) {
    auto parent = make_map();
    auto child  = page_map::create(&parent);

    ASTIA_CHECK(parent.valid() && child.valid());

    const astia::vaddr_t virt = kernel_window + 0x200000;
    const astia::paddr_t phys = 0x300000;

    ASTIA_CHECK(parent.map_4k(virt, phys, rw));
    ASTIA_CHECK(child.translate(virt) == phys);
    ASTIA_CHECK(!child.unmap(virt));
    ASTIA_CHECK(child.translate(virt) == phys);
    ASTIA_CHECK(parent.unmap(virt));
    ASTIA_CHECK(parent.translate(virt) == page_map::invalid);
    ASTIA_CHECK(child.translate(virt) == page_map::invalid);
    ASTIA_CHECK(parent.map_4k(virt, phys, rw));
    ASTIA_CHECK(child.translate(virt) == phys);
}

ASTIA_TEST(riscv64_page_map_never_publishes_private_half) {
    auto parent = make_map();
    auto child  = page_map::create(&parent);

    ASTIA_CHECK(parent.valid() && child.valid());

    const astia::vaddr_t user_virt    = private_window + 0x1000;
    const astia::vaddr_t private_virt = private_window + 0x2000;
    const astia::paddr_t user_phys    = 0x400000;
    const astia::paddr_t private_phys = 0x500000;

    ASTIA_CHECK(parent.map_4k(private_virt, private_phys, rw));
    ASTIA_CHECK(root_entries(child)[256] == 0);
    ASTIA_CHECK(child.translate(private_virt) == page_map::invalid);

    ASTIA_CHECK(child.map_4k(user_virt, user_phys, rw | page_flags::user));
    ASTIA_CHECK(child.translate(user_virt) == user_phys);
}
