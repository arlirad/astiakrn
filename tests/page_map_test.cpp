#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "arena.hpp"
#include "test.hpp"

#include <atomic>
#include <thread>
#include <vector>

namespace {
    using astia::arch::page_flags;
    using astia::arch::page_map;

    constexpr page_flags rw = page_flags::present | page_flags::writable;

    // page_map pulls its tables from the global kernel allocator, so point
    // that at the arena once and then hand out fresh address spaces.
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

    // An address inside the kernel half (kernel_base's PML4 slot).
    astia::vaddr_t kvirt(astia::vaddr_t offset) {
        return astia::arch::kernel_base + offset;
    }

    // Full-recursion address: every level takes the recursive slot, so it
    // aliases the root table page of whichever map the CPU is walking.
    astia::vaddr_t recursive_self(astia::usz offset = 0) {
        const astia::u64 slot = (astia::arch::recursive_base >> 39) & 0x1ff;

        return astia::arch::recursive_base + (slot << 30) + (slot << 21) + (slot << 12) +
               offset;
    }

    // Clears the simulated per-CPU root registers around a test: a leftover
    // root could coincide with a frame a later map reuses and wrongly license
    // the recursive window.
    struct cpu_model_guard {
        cpu_model_guard() {
            astia::arch::host_page_map_reset();
        }

        ~cpu_model_guard() {
            astia::arch::host_page_map_reset();
        }

        cpu_model_guard(const cpu_model_guard&)            = delete;
        cpu_model_guard& operator=(const cpu_model_guard&) = delete;
    };

    // Walk a root table the way the CPU does, without consulting any parent
    // fallback: the physical pointers are arena addresses in host tests.
    astia::paddr_t hardware_translate(astia::paddr_t root, astia::vaddr_t virt) {
        constexpr astia::u64 present      = 1ull << 0;
        constexpr astia::u64 huge         = 1ull << 7;
        constexpr astia::u64 address_mask = 0x000FFFFFFFFFF000ull;

        auto table = reinterpret_cast<const astia::u64*>(root);

        ASTIA_CHECK(table != nullptr);

        if (table == nullptr)
            return page_map::invalid;

        astia::u64 entry = table[(virt >> 39) & 0x1ff];

        if ((entry & present) == 0)
            return page_map::invalid;

        table = reinterpret_cast<const astia::u64*>(entry & address_mask);

        ASTIA_CHECK(table != nullptr);

        if (table == nullptr)
            return page_map::invalid;

        entry = table[(virt >> 30) & 0x1ff];

        if ((entry & present) == 0)
            return page_map::invalid;

        if ((entry & huge) != 0)
            return (entry & (~0ull << 30)) | (virt & 0x3fffffff);

        table = reinterpret_cast<const astia::u64*>(entry & address_mask);

        ASTIA_CHECK(table != nullptr);

        if (table == nullptr)
            return page_map::invalid;

        entry = table[(virt >> 21) & 0x1ff];

        if ((entry & present) == 0)
            return page_map::invalid;

        if ((entry & huge) != 0)
            return (entry & (~0ull << 21)) | (virt & 0x1fffff);

        table = reinterpret_cast<const astia::u64*>(entry & address_mask);

        ASTIA_CHECK(table != nullptr);

        if (table == nullptr)
            return page_map::invalid;

        entry = table[(virt >> 12) & 0x1ff];

        if ((entry & present) == 0)
            return page_map::invalid;

        return (entry & address_mask) | (virt & 0xfff);
    }
} // namespace

ASTIA_TEST(page_map_create_allocates_empty_root) {
    auto pm = make_map();

    ASTIA_CHECK(pm.valid());
    ASTIA_CHECK((pm.root() % 4096) == 0);
    ASTIA_CHECK(pm.parent() == nullptr);
    // A fresh root maps nothing.
    ASTIA_CHECK(pm.translate(0x1000) == page_map::invalid);
}

ASTIA_TEST(page_map_map_base_page_round_trip) {
    auto                 pm   = make_map();
    const astia::paddr_t phys = astia_test::arena_base + 0x200000;

    ASTIA_CHECK(pm.map(0x400000, phys, 1, rw));
    ASTIA_CHECK(pm.translate(0x400000) == phys);
    ASTIA_CHECK(pm.translate(0x400fff) == phys + 0xfff);
    // The next page is a different slot and stays unmapped.
    ASTIA_CHECK(pm.translate(0x401000) == page_map::invalid);
}

ASTIA_TEST(page_map_map_large_page_round_trip) {
    auto                 pm   = make_map();
    const astia::paddr_t phys = astia_test::arena_base + 0x400000; // 2 MiB aligned

    ASTIA_CHECK(pm.map(0x200000, phys, 512, (rw) | page_flags::large));
    ASTIA_CHECK(pm.translate(0x200000) == phys);
    ASTIA_CHECK(pm.translate(0x2fffff) == phys + 0xfffff);
}

ASTIA_TEST(page_map_map_large_page_moves_pat_to_bit_12) {
    auto                 pm   = make_map();
    const astia::paddr_t phys = astia_test::arena_base + 0x400000; // 2 MiB aligned

    ASTIA_CHECK(pm.map(0x200000, phys, 512,
                       (rw | page_flags::write_combining) | page_flags::large));

    // Walk PML4 -> PDPT -> PD for 0x200000.  Host tests can dereference the
    // table physical addresses because the arena is identity-mapped.
    constexpr astia::u64 present      = 1ull << 0;
    constexpr astia::u64 address_mask = 0x000FFFFFFFFFF000ull;

    const auto*      pml4  = reinterpret_cast<const astia::u64*>(pm.root());
    const astia::u64 pml4e = pml4[(0x200000ull >> 39) & 0x1ff];

    ASTIA_CHECK((pml4e & present) != 0);

    const auto*      pdpt  = reinterpret_cast<const astia::u64*>(pml4e & address_mask);
    const astia::u64 pdpte = pdpt[(0x200000ull >> 30) & 0x1ff];

    ASTIA_CHECK((pdpte & present) != 0);

    const auto*      pd  = reinterpret_cast<const astia::u64*>(pdpte & address_mask);
    const astia::u64 pde = pd[(0x200000ull >> 21) & 0x1ff];

    // PS occupies bit 7 on a huge page, so PAT must be at bit 12.
    ASTIA_CHECK((pde & (1ull << 7)) != 0);
    ASTIA_CHECK((pde & (1ull << 12)) != 0);

    // A plain 2 MiB mapping keeps the huge-page PAT bit clear.
    ASTIA_CHECK(pm.map(0x400000, phys + 0x200000, 512, (rw) | page_flags::large));

    const astia::u64 plain = pd[(0x400000ull >> 21) & 0x1ff];

    ASTIA_CHECK((plain & (1ull << 7)) != 0);
    ASTIA_CHECK((plain & (1ull << 12)) == 0);
}

ASTIA_TEST(page_map_map_base_page_splits_large_page) {
    auto             pm        = make_map();
    const astia::u64 base_phys = astia_test::arena_base + 0x200000;

    ASTIA_CHECK(pm.map(0x200000, base_phys, 512, (rw) | page_flags::large));

    // Punch a single 4 KiB page through the middle of the 2 MiB leaf; the
    // split must keep the surrounding frames mapped one page at a time.
    const astia::u64 page_phys = astia_test::arena_base + 0x600000;

    ASTIA_CHECK(pm.map(0x201000, page_phys, 1, rw));

    ASTIA_CHECK(pm.translate(0x201000) == page_phys);
    ASTIA_CHECK(pm.translate(0x200000) == base_phys);
    ASTIA_CHECK(pm.translate(0x203000) == base_phys + 0x3000);
    ASTIA_CHECK(pm.translate(0x2fffff) == base_phys + 0xfffff);
}

ASTIA_TEST(page_map_unmap_removes_4k) {
    auto pm = make_map();

    ASTIA_CHECK(pm.map(0x500000, astia_test::arena_base + 0x300000, 1, rw));
    ASTIA_CHECK(pm.unmap(0x500000));
    ASTIA_CHECK(pm.translate(0x500000) == page_map::invalid);
    // Unmapping something that is not there fails.
    ASTIA_CHECK(!pm.unmap(0x500000));
    ASTIA_CHECK(!pm.unmap(0x999000));
}

ASTIA_TEST(page_map_unmap_releases_empty_tables) {
    auto                 pm       = make_map();
    const astia::u64     virt     = 0x0000400000000000ull;
    const astia::paddr_t phys     = astia_test::arena_base + 0x200000;
    const astia::usz     baseline = astia::mm::kernel_frames().available_frames();

    ASTIA_CHECK(pm.map(virt, phys, 1, rw));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == baseline - 3);

    ASTIA_CHECK(pm.map(virt + 0x1000, phys + 0x1000, 1, rw));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == baseline - 3);

    ASTIA_CHECK(pm.unmap(virt));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == baseline - 3);
    ASTIA_CHECK(pm.unmap(virt + 0x1000));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == baseline);

    // A second round proves the frames returned to the allocator can be
    // handed out again, not merely dropped from the map.
    ASTIA_CHECK(pm.map(virt, phys, 1, rw));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == baseline - 3);
    ASTIA_CHECK(pm.unmap(virt));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == baseline);
    ASTIA_CHECK(pm.translate(virt) == page_map::invalid);
}

ASTIA_TEST(page_map_unmap_keeps_shared_kernel_tables) {
    auto                 parent = make_map();
    const astia::u64     first  = kvirt(0x000000);
    const astia::u64     second = kvirt(0x200000);
    const astia::paddr_t phys1  = astia_test::arena_base + 0x200000;
    const astia::paddr_t phys2  = astia_test::arena_base + 0x400000;
    const astia::usz     base   = astia::mm::kernel_frames().available_frames();

    ASTIA_CHECK(parent.map(first, phys1, 1, rw));
    ASTIA_CHECK(parent.map(second, phys2, 1, rw));

    {
        auto child = page_map::create(&parent);

        ASTIA_CHECK(child.valid());
        ASTIA_CHECK(child.translate(first) == phys1);
        ASTIA_CHECK(child.translate(second) == phys2);

        const astia::usz child_base = astia::mm::kernel_frames().available_frames();

        // The 4 KiB table becomes empty, but the page directory and PDPT are
        // still the child's kernel half: only the table frame may go.
        ASTIA_CHECK(parent.unmap(first));
        ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == child_base + 1);
        ASTIA_CHECK(child.translate(first) == page_map::invalid);
        ASTIA_CHECK(child.translate(second) == phys2);
        ASTIA_CHECK(hardware_translate(child.root(), second) == phys2);
    }

    // The child is gone, so the last unmap may now release every level.
    ASTIA_CHECK(parent.unmap(second));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == base);
}

ASTIA_TEST(page_map_protect_changes_flags) {
    auto             pm      = make_map();
    const astia::u64 virt    = 0x510000;
    const astia::u64 phys    = astia_test::arena_base + 0x310000;
    const auto       user_rw = rw | page_flags::user;

    ASTIA_CHECK(pm.map(virt, phys, 1, user_rw));
    ASTIA_CHECK(pm.user_accessible(virt));
    ASTIA_CHECK(pm.writable(virt));
    ASTIA_CHECK(pm.executable(virt));
    ASTIA_CHECK(pm.protect(virt, 1, page_flags::present | page_flags::user));
    ASTIA_CHECK(pm.translate(virt) == phys);
    ASTIA_CHECK(pm.user_accessible(virt));
    ASTIA_CHECK(!pm.writable(virt));
    ASTIA_CHECK(pm.executable(virt));
    ASTIA_CHECK(pm.protect(virt, 1, page_flags::present));
    ASTIA_CHECK(!pm.user_accessible(virt));
    ASTIA_CHECK(!pm.executable(virt));
    ASTIA_CHECK(!pm.protect(virt + 1, 1, rw));
    ASTIA_CHECK(!pm.protect(0x520000, 1, rw));
}

ASTIA_TEST(page_map_map_large_page_refuses_existing_table) {
    auto pm = make_map();

    ASTIA_CHECK(pm.map(0x300000, astia_test::arena_base + 0x300000, 1, rw));
    // 0x200000..0x400000 already has a page table, so a 2 MiB leaf cannot
    // replace it.
    ASTIA_CHECK(!pm.map(0x200000, astia_test::arena_base + 0x800000, 512,
                        (rw) | page_flags::large));
}

ASTIA_TEST(page_map_maps_higher_half) {
    auto             pm   = make_map();
    const astia::u64 virt = 0xffffffff80000000ull; // canonical, PML4 slot 511
    const astia::u64 phys = astia_test::arena_base + 0x300000;

    ASTIA_CHECK(pm.map(virt, phys, 1, rw));
    ASTIA_CHECK(pm.translate(virt) == phys);
}

ASTIA_TEST(page_map_maps_pci_high_window) {
    auto             pm   = make_map();
    const astia::u64 virt = 0xfffff00000000000ull; // first page of the PCI window
    const astia::u64 phys = astia_test::arena_base + 0x500000;

    ASTIA_CHECK(pm.map(virt, phys, 1, rw));
    ASTIA_CHECK(pm.translate(virt) == phys);
    ASTIA_CHECK(hardware_translate(pm.root(), virt) == phys);

    // A 4 KiB mapping covers exactly one page.
    ASTIA_CHECK(pm.translate(virt + 0x1000) == page_map::invalid);
}

ASTIA_TEST(page_map_rejects_misaligned_and_non_canonical) {
    auto pm = make_map();

    ASTIA_CHECK(!pm.map(0x1234, astia_test::arena_base + 0x900000, 1, rw));
    ASTIA_CHECK(!pm.map(0x600000, astia_test::arena_base + 0x1234, 1, rw));
    ASTIA_CHECK(!pm.map(0x200000, astia_test::arena_base + 0x1000, 512,
                        (rw) | page_flags::large));

    const astia::u64 non_canonical = 0x0001000000000000ull;

    ASTIA_CHECK(!pm.map(non_canonical, astia_test::arena_base + 0xa00000, 1, rw));
    ASTIA_CHECK(pm.translate(non_canonical) == page_map::invalid);
}

ASTIA_TEST(page_map_rejects_physical_above_address_width) {
    auto             pm   = make_map();
    const astia::u64 virt = 0x630000;
    const astia::u64 phys = astia_test::arena_base + 0x230000;

    // A mapping made before the rejections must keep resolving as it was.
    ASTIA_CHECK(pm.map(virt, phys, 1, rw));

    const astia::u64 above_width = 1ull << 52;

    // 1 << 52 is both 4 KiB and 2 MiB aligned, so only the width check can
    // reject it; masking would have aliased it onto physical 0.
    ASTIA_CHECK(!pm.map(virt + 0x1000, above_width, 1, rw));
    ASTIA_CHECK(!pm.map(virt + 0x1000, above_width + 0x1000, 1, rw));
    ASTIA_CHECK(!pm.map(virt + 0x1000, 1ull << 63, 1, rw));
    ASTIA_CHECK(!pm.map(virt + 0x1000, ~0ull & ~0xfffull, 1, rw));
    ASTIA_CHECK(!pm.map(0x200000, above_width, 512, (rw) | page_flags::large));
    ASTIA_CHECK(!pm.map(0x200000, above_width + 0x200000, 512, (rw) | page_flags::large));
    ASTIA_CHECK(!pm.map(0x200000, ~0ull & ~0x1fffffull, 512, (rw) | page_flags::large));

    // The rejected addresses installed nothing at all.
    ASTIA_CHECK(pm.translate(virt + 0x1000) == page_map::invalid);
    ASTIA_CHECK(pm.translate(0x200000) == page_map::invalid);

    // ...and the earlier mapping is untouched.
    ASTIA_CHECK(pm.translate(virt) == phys);
    ASTIA_CHECK(pm.writable(virt));
}

ASTIA_TEST(page_map_accepts_max_encodable_physical_address) {
    auto pm = make_map();

    // Highest 4 KiB frame whose base fits the entry field's 52 bits.
    const astia::u64 max_base    = (1ull << 52) - 0x1000;
    const astia::u64 max_aligned = ((1ull << 51) - 1) & ~0xfffull;
    // Highest 2 MiB frame: its last byte is the last encodable address.
    const astia::u64 max_2m = (1ull << 52) - 0x200000;

    ASTIA_CHECK(pm.map(0x640000, max_aligned, 1, rw));
    ASTIA_CHECK(pm.translate(0x640000) == max_aligned);
    ASTIA_CHECK(pm.map(0x641000, max_base, 1, rw));
    ASTIA_CHECK(pm.translate(0x641fff) == max_base + 0xfff);
    ASTIA_CHECK(pm.map(0x400000, max_2m, 512, (rw) | page_flags::large));
    ASTIA_CHECK(pm.translate(0x400000) == max_2m);
    ASTIA_CHECK(pm.translate(0x5fffff) == max_2m + 0x1fffff);
}

ASTIA_TEST(page_map_device_flag_is_noop_on_x86_64) {
    auto             pm    = make_map();
    const astia::u64 virt  = 0x610000;
    const astia::u64 phys  = astia_test::arena_base + 0x410000;
    const auto       flags = rw | page_flags::user | page_flags::device;

    ASTIA_CHECK(pm.map(virt, phys, 1, flags));
    ASTIA_CHECK(pm.translate(virt) == phys);
    ASTIA_CHECK(pm.writable(virt));
    ASTIA_CHECK(pm.user_accessible(virt));
    ASTIA_CHECK(pm.executable(virt));

    // device must not stop no_execute from taking effect.
    ASTIA_CHECK(pm.protect(virt, 1,
                           page_flags::present | page_flags::user | page_flags::device |
                               page_flags::no_execute));
    ASTIA_CHECK(!pm.writable(virt));
    ASTIA_CHECK(pm.user_accessible(virt));
    ASTIA_CHECK(!pm.executable(virt));
}

ASTIA_TEST(page_map_unmap_removes_4k_over_split) {
    auto             pm        = make_map();
    const astia::u64 base_phys = astia_test::arena_base + 0x200000;

    ASTIA_CHECK(pm.map(0x200000, base_phys, 512, (rw) | page_flags::large));
    ASTIA_CHECK(pm.map(0x201000, astia_test::arena_base + 0x600000, 1, rw));
    ASTIA_CHECK(pm.unmap(0x201000));
    ASTIA_CHECK(pm.translate(0x201000) == page_map::invalid);
    // Only that one page went away.
    ASTIA_CHECK(pm.translate(0x200000) == base_phys);
    ASTIA_CHECK(pm.translate(0x202000) == base_phys + 0x2000);
}

// --- parent pagemaps -------------------------------------------------------

ASTIA_TEST(page_map_child_shares_parent_kernel_half) {
    auto             parent = make_map();
    const astia::u64 phys   = astia_test::arena_base + 0x200000;

    ASTIA_CHECK(parent.map(kvirt(0x400000), phys, 1, rw));

    auto child = page_map::create(&parent);

    ASTIA_CHECK(child.valid());
    ASTIA_CHECK(child.parent() == &parent);
    // The child's hardware walk sees the parent's kernel mapping...
    ASTIA_CHECK(child.translate(kvirt(0x400000)) == phys);
    // ...while its own (user) half starts empty.
    ASTIA_CHECK(child.translate(0x400000) == page_map::invalid);
}

ASTIA_TEST(page_map_without_parent_sees_no_kernel_mappings) {
    auto parent = make_map();

    ASTIA_CHECK(parent.map(kvirt(0x600000), astia_test::arena_base + 0x200000, 1, rw));

    auto orphan = make_map(); // no parent: nothing shared

    ASTIA_CHECK(orphan.parent() == nullptr);
    ASTIA_CHECK(orphan.translate(kvirt(0x600000)) == page_map::invalid);
}

ASTIA_TEST(page_map_parent_fallback_for_late_kernel_maps) {
    auto parent = make_map();
    auto child  = page_map::create(&parent);

    ASTIA_CHECK(child.valid());

    // Mapped on the parent *after* the child copied its (empty) kernel
    // half, so the child's own top-level slot knows nothing about it...
    const astia::u64 virt = kvirt(0x800000);
    const astia::u64 phys = astia_test::arena_base + 0x300000;

    ASTIA_CHECK(parent.map(virt, phys, 1, rw));

    // ...translate still finds it through the parent.
    ASTIA_CHECK(child.translate(virt) == phys);
    ASTIA_CHECK(child.translate(virt) == parent.translate(virt));
}

ASTIA_TEST(page_map_late_kernel_slot_reaches_existing_children) {
    // The generic MMIO window lives in PML4 slot 384, which is still empty
    // when early processes are created.
    constexpr astia::u64 late_slot = 0xFFFFC00000000000ull;

    auto parent = make_map();
    auto child  = page_map::create(&parent);

    ASTIA_CHECK(parent.valid());

    if (!parent.valid())
        return;

    ASTIA_CHECK(child.valid());

    if (!child.valid())
        return;

    const astia::u64 virt = late_slot + 0x200000;
    const astia::u64 phys = astia_test::arena_base + 0x400000;
    const astia::usz slot = (virt >> 39) & 0x1ff;

    ASTIA_CHECK(
        ((reinterpret_cast<const astia::u64*>(child.root())[slot]) & (1ull << 0)) == 0);

    // Populate a kernel slot that did not exist when the child was created.
    ASTIA_CHECK(parent.map(virt, phys, 1, rw));

    const astia::u64 parent_entry =
        reinterpret_cast<const astia::u64*>(parent.root())[slot];
    const astia::u64 child_entry =
        reinterpret_cast<const astia::u64*>(child.root())[slot];

    // The child's own root now points at the parent's PDPT, so the hardware
    // walk — not just translate()'s parent fallback — resolves the mapping.
    ASTIA_CHECK((parent_entry & (1ull << 0)) != 0);
    ASTIA_CHECK(child_entry == parent_entry);
    ASTIA_CHECK(hardware_translate(child.root(), virt) == phys);
}

ASTIA_TEST(page_map_child_maps_only_its_own_half) {
    auto             parent = make_map();
    auto             child  = page_map::create(&parent);
    const astia::u64 phys   = astia_test::arena_base + 0x200000;

    ASTIA_CHECK(child.map(0x700000, phys, 1, rw));
    ASTIA_CHECK(child.translate(0x700000) == phys);
    // The parent is untouched: child maps only touch the child.
    ASTIA_CHECK(parent.translate(0x700000) == page_map::invalid);
}

// --- recursive mapping -----------------------------------------------------

ASTIA_TEST(page_map_recursive_slot_points_at_own_root) {
    auto parent = make_map();

    ASTIA_CHECK(parent.map(0x400000, astia_test::arena_base + 0x200000, 1, rw));

    auto child = page_map::create(&parent);

    ASTIA_CHECK(child.valid());
    ASTIA_CHECK(parent.root() != child.root());

    // A walk that takes every level through the recursive slot ends up
    // reading the root page itself: PML4[slot] -> root -> ... -> root, so
    // the full-recursion address aliases the root table page. Each map's
    // alias must resolve to *its own* root, not the parent's.
    const astia::u64 off  = 0x123;
    const astia::u64 self = recursive_self(off);

    ASTIA_CHECK(parent.translate(self) == parent.root() + off);
    ASTIA_CHECK(child.translate(self) == child.root() + off);
    ASTIA_CHECK(parent.translate(self) != child.root() + off);
}

ASTIA_TEST(page_map_recursive_window_is_reserved) {
    auto pm = make_map();

    // Nothing may be mapped on top of the self-referencing slot...
    ASTIA_CHECK(!pm.map(astia::arch::recursive_base + 0x1000,
                        astia_test::arena_base + 0x200000, 1, rw));
    ASTIA_CHECK(!pm.map(astia::arch::recursive_base + 0x200000,
                        astia_test::arena_base + 0x400000, 512,
                        (rw) | page_flags::large));
    ASTIA_CHECK(!pm.unmap(recursive_self()));

    // ...but the window still translates through the self-entry: the
    // full-recursion address resolves to the root page at offset 0.
    ASTIA_CHECK(pm.translate(recursive_self()) == pm.root());
}

ASTIA_TEST(page_map_recursive_window_is_per_cpu) {
    cpu_model_guard model;
    auto            a = make_map();
    auto            b = make_map();

    ASTIA_CHECK(a.root() != b.root());
    ASTIA_CHECK(a.map(0x400000, astia_test::arena_base + 0x200000, 1, rw));
    ASTIA_CHECK(b.map(0x400000, astia_test::arena_base + 0x300000, 1, rw));

    // CPU 0 runs A while CPU 1 runs B, so the process-global "last activated"
    // map can no longer stand in for the per-CPU root register.
    astia::arch::host_page_map_run_on_cpu(0);
    a.activate();
    astia::arch::host_page_map_run_on_cpu(1);
    b.activate();

    astia::arch::host_page_map_run_on_cpu(0);
    ASTIA_CHECK(astia::arch::host_page_map_installed_root() == a.root());

    // Each CPU resolves the recursive window through its own root.
    ASTIA_CHECK(a.translate(recursive_self(0x40)) == a.root() + 0x40);
    // A map this CPU is not running is read through the direct map, never
    // through CPU 0's window.
    ASTIA_CHECK(b.translate(recursive_self(0x40)) == b.root() + 0x40);
}

ASTIA_TEST(page_map_switch_rebinds_recursive_window) {
    cpu_model_guard model;
    auto            a = make_map();
    auto            b = make_map();

    const astia::u64 a_phys = astia_test::arena_base + 0x500000;
    const astia::u64 b_phys = astia_test::arena_base + 0x600000;

    astia::arch::host_page_map_run_on_cpu(0);
    a.activate();

    ASTIA_CHECK(a.map(0x500000, a_phys, 1, rw));
    ASTIA_CHECK(a.translate(0x500000) == a_phys);

    // An address-space switch on this CPU rebinds the window: the new root's
    // recursive slot is what the alias resolves through from now on.
    b.activate();
    ASTIA_CHECK(astia::arch::host_page_map_installed_root() == b.root());

    ASTIA_CHECK(b.map(0x500000, b_phys, 1, rw));
    ASTIA_CHECK(b.translate(0x500000) == b_phys);
    ASTIA_CHECK(a.translate(0x500000) == a_phys);
    ASTIA_CHECK(b.translate(recursive_self(0x80)) == b.root() + 0x80);
    ASTIA_CHECK(a.translate(recursive_self(0x80)) == a.root() + 0x80);
}

ASTIA_TEST(page_map_foreign_map_write_uses_its_own_tables) {
    cpu_model_guard model;
    auto            a = make_map();
    auto            b = make_map();

    const astia::u64 phys = astia_test::arena_base + 0x700000;

    astia::arch::host_page_map_run_on_cpu(0);
    a.activate();
    astia::arch::host_page_map_run_on_cpu(1);
    b.activate();
    astia::arch::host_page_map_run_on_cpu(0);

    // CPU 0 runs A but some kernel path maps into B (fork/exec staging for
    // an address space that is not current here). The write must land in B's
    // tables, not be routed through CPU 0's A window.
    ASTIA_CHECK(b.map(0x600000, phys, 1, rw));
    ASTIA_CHECK(b.translate(0x600000) == phys);
    ASTIA_CHECK(a.translate(0x600000) == page_map::invalid);
}

ASTIA_TEST(page_map_prepare_window_pins_leaf_installs) {
    cpu_model_guard model;
    auto            map = make_map();

    constexpr astia::vaddr_t base  = 0x20000000;
    constexpr astia::usz     pages = 1024; // 4 MiB

    ASTIA_CHECK(map.prepare_window(base, pages));

    const astia::usz after_prepare = astia::mm::kernel_frames().available_frames();

    for (astia::usz i = 0; i < pages; ++i) {
        const astia::u64 phys = astia_test::arena_base + (i % 512) * 4096;

        ASTIA_CHECK(map.install_leaf(base + i * 4096, phys, rw) ==
                    page_map::leaf_install::installed);
    }

    // Leaf installs never allocate: the whole hierarchy was prepared.
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == after_prepare);

    for (astia::usz i = 0; i < pages; ++i) {
        const astia::u64 phys = astia_test::arena_base + (i % 512) * 4096;

        ASTIA_CHECK(map.translate(base + i * 4096) == phys);
    }

    ASTIA_CHECK(map.install_leaf(base, astia_test::arena_base, rw) ==
                page_map::leaf_install::already_present);
    ASTIA_CHECK(map.install_leaf(base + pages * 4096, astia_test::arena_base, rw) ==
                page_map::leaf_install::no_table);
    ASTIA_CHECK(map.install_leaf(base + 1, astia_test::arena_base, rw) ==
                page_map::leaf_install::bad_address);

    // The window's tables are pinned for the map's lifetime.
    ASTIA_CHECK(!map.unmap(base));
    ASTIA_CHECK(map.translate(base) == astia_test::arena_base);
}

ASTIA_TEST(page_map_prepare_kernel_window_reaches_children) {
    cpu_model_guard model;
    auto            parent = make_map();

    constexpr astia::usz pages = 4;

    ASTIA_CHECK(parent.prepare_window(kvirt(0), pages));

    auto child = make_map(&parent);

    const astia::u64 phys = astia_test::arena_base + 0x400000;

    ASTIA_CHECK(parent.install_leaf(kvirt(0), phys, rw) ==
                page_map::leaf_install::installed);
    // Kernel-half tables are shared through the PML4 entry the child copied.
    ASTIA_CHECK(child.translate(kvirt(0)) == phys);
}

ASTIA_TEST(page_map_window_installs_are_thread_safe) {
    cpu_model_guard model;
    auto            map = make_map();

    constexpr unsigned threads = 4;

    constexpr astia::usz     per_thread = 256;
    constexpr astia::vaddr_t base       = 0x30000000;

    ASTIA_CHECK(map.prepare_window(base, threads * per_thread));

    std::atomic<unsigned>    failures{0};
    std::vector<std::thread> workers;

    workers.reserve(threads);

    for (unsigned t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            for (astia::usz i = 0; i < per_thread; ++i) {
                const astia::usz index = t * per_thread + i;
                const astia::u64 phys  = astia_test::arena_base + (index % 512) * 4096;

                if (map.install_leaf(base + index * 4096, phys, rw) !=
                    page_map::leaf_install::installed)
                    ++failures;
            }
        });
    }

    for (auto& worker : workers) {
        worker.join();
    }

    ASTIA_CHECK(failures.load() == 0);

    for (astia::usz index = 0; index < threads * per_thread; ++index) {
        const astia::u64 phys = astia_test::arena_base + (index % 512) * 4096;

        ASTIA_CHECK(map.translate(base + index * 4096) == phys);
    }
}

ASTIA_TEST(page_map_prepared_window_grows) {
    cpu_model_guard model;
    auto            map = make_map();

    constexpr astia::vaddr_t base = 0x40000000;

    ASTIA_CHECK(map.prepare_window(base, 512)); // 2 MiB

    ASTIA_CHECK(map.install_leaf(base, astia_test::arena_base, rw) ==
                page_map::leaf_install::installed);

    const astia::usz before = astia::mm::kernel_frames().available_frames();

    ASTIA_CHECK(map.prepare_window(base, 1024)); // grow to 4 MiB

    // The new chunk needed one more PT.
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() < before);

    const astia::u64 phys = astia_test::arena_base + 4096;

    ASTIA_CHECK(map.install_leaf(base + 512 * 4096, phys, rw) ==
                page_map::leaf_install::installed);
    ASTIA_CHECK(map.translate(base) == astia_test::arena_base);
    ASTIA_CHECK(map.translate(base + 512 * 4096) == phys);
    ASTIA_CHECK(!map.unmap(base + 512 * 4096));

    // A window can grow from its base, not move away from it.
    ASTIA_CHECK(!map.prepare_window(base + 4096, 1024));
}
