// Host test for Sv32 top-level entry publication.
//
// Compiles the shipping src/arch/riscv32/page_map.cpp against the fixed test
// arena so the frame-allocator path is the one the kernel uses.  The Sv32
// split puts the shared kernel half at slots >= 512 (addresses >= 2 GiB) and
// the private user half below it; the heap window lives in the low half.

#include <astia/arch/page_map.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "arena.hpp"
#include "test.hpp"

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

    constexpr astia::usz kernel_slot = 512;

    // First kernel-half slot: 0x80000000 >> 22 == 512.
    constexpr astia::vaddr_t kernel_window = 0x80000000ull;

    // Slot 64, well inside the low half where devices, the heap window and
    // user mappings coexist.
    constexpr astia::vaddr_t low_window = 0x10000000ull;

    const astia::u32* root_entries(const page_map& map) {
        return reinterpret_cast<const astia::u32*>(map.root());
    }
} // namespace

ASTIA_TEST(riscv32_page_map_publishes_new_kernel_table) {
    auto parent = make_map();

    ASTIA_CHECK(parent.valid());

    auto child = page_map::create(&parent);

    ASTIA_CHECK(child.valid());

    const astia::vaddr_t virt  = kernel_window + 0x1000;
    const astia::vaddr_t virt2 = virt + 0x1000;
    const astia::paddr_t phys  = astia_test::arena_base + 0x200000;
    const astia::paddr_t phys2 = phys + 0x1000;

    ASTIA_CHECK(root_entries(child)[kernel_slot] == 0);
    ASTIA_CHECK(child.translate(virt) == page_map::invalid);

    // The first page in the slot allocates a new top-level table.
    ASTIA_CHECK(parent.map_4k(virt, phys, rw));
    ASTIA_CHECK(parent.translate(virt) == phys);

    // The child's own root carries the entry, so the hardware walk (not
    // translate()'s parent fallback) resolves it.
    ASTIA_CHECK(root_entries(parent)[kernel_slot] != 0);
    ASTIA_CHECK(root_entries(child)[kernel_slot] == root_entries(parent)[kernel_slot]);
    ASTIA_CHECK(child.translate(virt) == phys);

    // Once the table is shared, a later leaf update needs no publication.
    ASTIA_CHECK(parent.map_4k(virt2, phys2, rw));
    ASTIA_CHECK(child.translate(virt2) == phys2);
}

ASTIA_TEST(riscv32_page_map_unmap_reaches_children) {
    auto parent = make_map();

    ASTIA_CHECK(parent.valid());

    auto child = page_map::create(&parent);

    ASTIA_CHECK(child.valid());

    const astia::vaddr_t virt = kernel_window + 0x200000;
    const astia::paddr_t phys = astia_test::arena_base + 0x300000;

    ASTIA_CHECK(parent.map_4k(virt, phys, rw));
    ASTIA_CHECK(child.translate(virt) == phys);

    // Last page of the shared table: the child must stop resolving it even
    // though the collectively owned top-level entry is not released.
    ASTIA_CHECK(parent.unmap(virt));
    ASTIA_CHECK(parent.translate(virt) == page_map::invalid);
    ASTIA_CHECK(child.translate(virt) == page_map::invalid);

    // The empty table stayed reachable, so remapping reuses it and the child
    // sees the new leaf without another top-level publication.
    ASTIA_CHECK(parent.map_4k(virt, phys, rw));
    ASTIA_CHECK(child.translate(virt) == phys);
}

ASTIA_TEST(riscv32_page_map_never_publishes_low_half) {
    auto parent = make_map();

    ASTIA_CHECK(parent.valid());

    // Created first: the heap/device slot is empty in the parent, so any
    // later kernel mapping there changes the parent's top-level entry.
    auto child = page_map::create(&parent);

    ASTIA_CHECK(child.valid());

    const astia::vaddr_t user_virt   = low_window + 0x1000;
    const astia::vaddr_t kernel_virt = low_window;
    const astia::paddr_t user_phys   = astia_test::arena_base + 0x400000;
    const astia::paddr_t kernel_phys = astia_test::arena_base + 0x500000;

    // The child owns a user mapping in the very slot the kernel will fill.
    ASTIA_CHECK(child.map_4k(user_virt, user_phys, rw | page_flags::user));
    ASTIA_CHECK(child.translate(user_virt) == user_phys);

    ASTIA_CHECK(parent.map_4k(kernel_virt, kernel_phys, rw));

    // A blind low-half publication would have replaced the child's private
    // table with the kernel's and wiped this mapping.
    ASTIA_CHECK(child.translate(user_virt) == user_phys);

    // The later kernel mapping is not published into the child's private
    // low-half snapshot (the documented trade-off of the low-half strategy).
    ASTIA_CHECK(child.translate(kernel_virt) == page_map::invalid);
}

ASTIA_TEST(riscv32_page_map_child_cannot_unmap_a_shared_kernel_block) {
    auto parent = make_map();

    ASTIA_CHECK(parent.valid());

    // Install a level-1 block (4 MiB megapage leaf) in the shared kernel
    // slot before creating the child, so the child shares it by value.
    const astia::vaddr_t window = 0x80000000ull;
    const astia::u32     block =
        ((astia_test::arena_base >> 12) << 10) | 0xcfu; // V|R|W|X|A|D

    auto* parent_root = const_cast<astia::u32*>(root_entries(parent));

    parent_root[kernel_slot] = block;

    auto child = page_map::create(&parent);

    ASTIA_CHECK(child.valid());
    ASTIA_CHECK(root_entries(child)[kernel_slot] == block);

    // The child must refuse: clearing its copy would desynchronise the
    // registry.
    ASTIA_CHECK(!child.unmap(window));
    ASTIA_CHECK(root_entries(child)[kernel_slot] == block);
    ASTIA_CHECK(root_entries(parent)[kernel_slot] == block);

    // The root unmaps it and publishes the clear to every child.
    ASTIA_CHECK(parent.unmap(window));
    ASTIA_CHECK(root_entries(parent)[kernel_slot] == 0);
    ASTIA_CHECK(root_entries(child)[kernel_slot] == 0);
}

// The PCIe MMIO32 window starts at 0x40000000 (slot 256), below the Sv32
// supervisor split.  The user layout keeps every user window below it, so a
// BAR mapped at driver-probe time must reach address spaces created earlier -
// the #815 case.
ASTIA_TEST(riscv32_page_map_publishes_pci_window) {
    auto parent = make_map();

    ASTIA_CHECK(parent.valid());

    auto child = page_map::create(&parent);

    ASTIA_CHECK(child.valid());

    constexpr astia::usz pci_slot = 256;
    const astia::vaddr_t virt     = 0x40000000ull + 0x1000;
    const astia::paddr_t phys     = astia_test::arena_base + 0x600000;

    ASTIA_CHECK(root_entries(child)[pci_slot] == 0);

    // A driver maps its BAR after the child already exists.
    ASTIA_CHECK(parent.map_4k(virt, phys, rw));
    ASTIA_CHECK(root_entries(parent)[pci_slot] != 0);
    ASTIA_CHECK(root_entries(child)[pci_slot] == root_entries(parent)[pci_slot]);
    ASTIA_CHECK(child.translate(virt) == phys);

    // Unmap is published the same way.
    ASTIA_CHECK(parent.unmap(virt));
    ASTIA_CHECK(child.translate(virt) == page_map::invalid);
}

// The slot just below the PCI window stays a private snapshot: a kernel
// mapping there after the child exists must not replace the child's table.
ASTIA_TEST(riscv32_page_map_keeps_slot_below_pci_window_private) {
    auto parent = make_map();

    ASTIA_CHECK(parent.valid());

    auto child = page_map::create(&parent);

    ASTIA_CHECK(child.valid());

    constexpr astia::usz slot        = 255;
    const astia::vaddr_t child_virt  = 0x3fc00000ull + 0x1000;
    const astia::vaddr_t parent_virt = 0x3fc00000ull;
    const astia::paddr_t child_phys  = astia_test::arena_base + 0x700000;
    const astia::paddr_t parent_phys = astia_test::arena_base + 0x701000;

    ASTIA_CHECK(child.map_4k(child_virt, child_phys, rw | page_flags::user));

    const astia::u32 child_entry = root_entries(child)[slot];

    ASTIA_CHECK(child_entry != 0);

    ASTIA_CHECK(parent.map_4k(parent_virt, parent_phys, rw));

    ASTIA_CHECK(root_entries(child)[slot] == child_entry);
    ASTIA_CHECK(child.translate(child_virt) == child_phys);
}
