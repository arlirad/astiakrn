#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "arena.hpp"
#include "test.hpp"
#include <sys/wait.h>

#include <signal.h>
#include <unistd.h>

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

ASTIA_TEST(i686_page_map_late_kernel_slot_reaches_grandchildren) {
    page_map root       = make_map();
    page_map child      = make_map(&root);
    page_map grandchild = make_map(&child);

    ASTIA_CHECK(root.valid());
    ASTIA_CHECK(child.valid());
    ASTIA_CHECK(grandchild.valid());

    constexpr astia::u64 virt = 0xD9000000;
    constexpr astia::usz slot = virt >> 22;
    const astia::u64     phys = astia_test::arena_base + 0x600000;

    const auto* grand_root =
        reinterpret_cast<const astia::u32*>(static_cast<astia::usz>(grandchild.root()));

    ASTIA_CHECK(grand_root[slot] == 0);

    ASTIA_CHECK(root.map_4k(virt, phys, rw));

    const auto* root_root =
        reinterpret_cast<const astia::u32*>(static_cast<astia::usz>(root.root()));

    // The publish walk reaches every level that still inherits the slot.
    ASTIA_CHECK(root_root[slot] != 0);
    ASTIA_CHECK(grand_root[slot] == root_root[slot]);
}

ASTIA_TEST(i686_page_map_publish_stops_at_private_child_table) {
    page_map root  = make_map();
    page_map child = make_map(&root);

    constexpr astia::u64 virt       = 0xD9000000;
    constexpr astia::usz slot       = virt >> 22;
    const astia::u64     child_phys = astia_test::arena_base + 0x700000;
    const astia::u64     root_phys  = astia_test::arena_base + 0x800000;

    // The child clones the slot for its own mapping first.
    ASTIA_CHECK(child.map_4k(virt, child_phys, rw));

    const auto* child_root =
        reinterpret_cast<const astia::u32*>(static_cast<astia::usz>(child.root()));
    const astia::u32 private_entry = child_root[slot];

    ASTIA_CHECK(private_entry != 0);

    ASTIA_CHECK(root.map_4k(virt, root_phys, rw));

    // The publish walk stops at the child's private table instead of
    // overwriting its mapping.
    ASTIA_CHECK(child_root[slot] == private_entry);
    ASTIA_CHECK(child.translate(virt) == child_phys);
}

ASTIA_TEST(i686_page_map_new_user_slot_is_user_accessible) {
    page_map map = make_map();

    // A fresh top-level slot: the PDE itself must carry the user bit, not
    // only the PTE - the CPU checks both, so a supervisor PDE faults the
    // first ring-3 access even though the PTE is user.
    ASTIA_CHECK(
        map.map_4k(0x10000000, 0x00200000,
                   page_flags::present | page_flags::writable | page_flags::user));
    ASTIA_CHECK(map.user_accessible(0x10000000));
}

ASTIA_TEST(i686_page_map_protect_upgrades_user_pde) {
    page_map map = make_map();

    // A supervisor mapping first: the fresh PDE carries no user bit.
    ASTIA_CHECK(
        map.map_4k(0x10000000, 0x00200000, page_flags::present | page_flags::writable));
    ASTIA_CHECK(!map.user_accessible(0x10000000));

    // Making the page user must upgrade the PDE too, or ring 3 still faults.
    ASTIA_CHECK(map.protect_4k(0x10000000, page_flags::present | page_flags::writable |
                                               page_flags::user));
    ASTIA_CHECK(map.user_accessible(0x10000000));
}

ASTIA_TEST(i686_page_map_late_kernel_slot_reaches_existing_children) {
    page_map parent = make_map();
    page_map child  = make_map(&parent);

    ASTIA_CHECK(parent.valid());
    ASTIA_CHECK(child.valid());

    // A kernel-half address (slot >= 0x300) whose top-level entry is still
    // empty when the child copies the parent's half.
    constexpr astia::u64 virt = 0xD9000000;
    constexpr astia::usz slot = virt >> 22;
    const astia::u64     phys = astia_test::arena_base + 0x500000;

    const auto* child_root =
        reinterpret_cast<const astia::u32*>(static_cast<astia::usz>(child.root()));

    ASTIA_CHECK(child_root[slot] == 0);

    ASTIA_CHECK(parent.map_4k(virt, phys, rw));

    const auto* parent_root =
        reinterpret_cast<const astia::u32*>(static_cast<astia::usz>(parent.root()));

    // The child's own root points at the new table: the hardware walk, not
    // just translate()'s parent fallback, resolves the mapping.
    ASTIA_CHECK(parent_root[slot] != 0);
    ASTIA_CHECK(child_root[slot] == parent_root[slot]);
    ASTIA_CHECK(child.translate(virt) == phys);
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

ASTIA_TEST(i686_page_map_record_table_exhaustion_traps) {
    const pid_t child = fork();

    ASTIA_CHECK(child >= 0);

    if (child == 0) {
        // Every live map holds one ownership record; keep them alive until
        // the fixed table is full, then one more create() must trap rather
        // than return a map the registry cannot see. The exact index depends
        // on records leaked by earlier tests, so the loop just over-fills.
        page_map maps[65];

        for (auto& map : maps) {
            map = make_map();
        }

        _exit(0);
    }

    int status = 0;

    ASTIA_CHECK(waitpid(child, &status, 0) == child);
    ASTIA_CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGILL);
}

ASTIA_TEST(i686_page_map_installed_root_destruction_traps) {
    const pid_t child = fork();

    ASTIA_CHECK(child >= 0);

    if (child == 0) {
        alignas(page_map) static astia::u8 storage[sizeof(page_map)];
        auto*                              map = new (storage) page_map(make_map());

        // The CPU walks this root right now: destroying it cannot return its
        // tables, so the host test traps instead of silently leaking.
        map->activate();
        map->~page_map();

        _exit(0);
    }

    int status = 0;

    ASTIA_CHECK(waitpid(child, &status, 0) == child);
    ASTIA_CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGILL);
}
