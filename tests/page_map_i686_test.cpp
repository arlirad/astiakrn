#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "arena.hpp"
#include "test.hpp"

// Host-side tests of the 32-bit x86 page_map.  The arena backs "physical"
// memory (see tests/support/arena.hpp); ASTIA_HOST_TEST compiles out the
// privileged CR3/invlpg instructions.

namespace astia::arch {
#ifdef ASTIA_HOST_TEST
    extern int astia_host_reparented_children;
    extern int astia_host_registrations;
#endif
} // namespace astia::arch

namespace {
    using astia::arch::page_flags;
    using astia::arch::page_map;

    constexpr page_flags rw = page_flags::present | page_flags::writable;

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
} // namespace

ASTIA_TEST(i686_page_map_child_sees_parent) {
    page_map parent = make_map();

    ASTIA_CHECK(parent.valid());
    ASTIA_CHECK(parent.map_4k(0x00100000, 0x00200000, rw));

    page_map child = make_map(&parent);

    ASTIA_CHECK(child.valid());
    ASTIA_CHECK(child.translate(0x00100000) == 0x00200000);
}

ASTIA_TEST(i686_page_map_write_clones) {
    page_map parent = make_map();

    ASTIA_CHECK(parent.map_4k(0x00100000, 0x00200000, rw));

    page_map child = make_map(&parent);

    ASTIA_CHECK(child.map_4k(0x00100000, 0x00300000, rw));

    ASTIA_CHECK(child.translate(0x00100000) == 0x00300000);
    ASTIA_CHECK(parent.translate(0x00100000) == 0x00200000);
}

ASTIA_TEST(i686_page_map_child_outlives_parent) {
    alignas(page_map) static astia::u8 storage[sizeof(page_map)];
    auto*                              parent = new (storage) page_map(make_map());

    ASTIA_CHECK(parent->valid());
    ASTIA_CHECK(parent->map_4k(0x00100000, 0x00200000, rw));

    page_map child = make_map(parent);

    ASTIA_CHECK(child.translate(0x00100000) == 0x00200000);

    // The child inherits the parent's table; destroying the parent must not
    // free it out from under the child.
    parent->~page_map();

    ASTIA_CHECK(child.translate(0x00100000) == 0x00200000);
    ASTIA_CHECK(child.map_4k(0x00200000, 0x00400000, rw));
    ASTIA_CHECK(child.translate(0x00200000) == 0x00400000);
}

ASTIA_TEST(i686_page_map_direct_child_is_protected) {
    page_map parent = make_map();

    ASTIA_CHECK(parent.map_4k(0x00100000, 0x00200000, rw));

    page_map child = make_map(&parent);

    ASTIA_CHECK(child.translate(0x00100000) == 0x00200000);

    const astia::usz before = astia::mm::kernel_frames().available_frames();

    ASTIA_CHECK(parent.unmap(0x00100000));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before);
}

ASTIA_TEST(i686_page_map_reparented_child_is_protected) {
    page_map grandparent = make_map();

    ASTIA_CHECK(grandparent.map_4k(0x00100000, 0x00200000, rw));

    alignas(page_map) static astia::u8 storage[sizeof(page_map)];
    auto* parent = new (storage) page_map(make_map(&grandparent));

    page_map child = make_map(parent);

    ASTIA_CHECK(child.translate(0x00100000) == 0x00200000);

    // The child reparents to the grandparent; the grandparent's unmap must
    // then see it and keep the inherited table frame alive.
    parent->~page_map();

    ASTIA_CHECK(astia::arch::astia_host_registrations >= 2);
    ASTIA_CHECK(astia::arch::astia_host_reparented_children == 1);

    const astia::usz before = astia::mm::kernel_frames().available_frames();

    ASTIA_CHECK(grandparent.unmap(0x00100000));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before);
}

ASTIA_TEST(i686_page_map_writable_flag) {
    page_map map = make_map();

    ASTIA_CHECK(map.map_4k(0x00100000, 0x00200000, rw));
    ASTIA_CHECK(map.writable(0x00100000));

    ASTIA_CHECK(map.protect_4k(0x00100000, page_flags::present));
    ASTIA_CHECK(!map.writable(0x00100000));
}

ASTIA_TEST(i686_page_map_unmap) {
    page_map map = make_map();

    ASTIA_CHECK(map.map_4k(0x00100000, 0x00200000, rw));
    ASTIA_CHECK(map.unmap(0x00100000));
    ASTIA_CHECK(map.translate(0x00100000) == page_map::invalid);
}
