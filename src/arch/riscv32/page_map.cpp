#include "page_map.hpp"

#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>

#if !defined(ASTIA_HOST_TEST)
#include <astia/arch/user_layout.hpp>
#endif

#if defined(ASTIA_RISCV32_GENERIC)
#include <astia/mm/frame/allocator.hpp>
#endif

#include "csr.hpp"

// Sv32 implementation of the shared page_map API for the RISC-V 32-bit port.
//
// Sv32 has two levels: a level-1 entry covers 4 MiB as a megapage leaf, a
// level-0 entry covers 4 KiB.  A PTE stores a 22-bit PPN at [31:10], so the
// physical address is (entry & mask) << 2 - never the raw physical address.
//
// Table frames come from the generic frame allocator once it is live; the
// static bounded arena only serves the early kernel map built before frames
// exist.  Both paths are behind the shared page_map API.
//
// The kernel occupies the upper half at 0x80000000, so level-1 slots 0..511
// (below 2 GiB) are the private user half and slots 512..1023 are the shared
// kernel half.  A child map points at the kernel's own top-level table entries
// for the shared half, so a leaf update propagates by construction; only a
// top-level entry that is created or released later needs publication through
// the parent/child registry.  Children of the kernel map also clone its
// low-half supervisor mappings (devices and the heap window), so the kernel
// stays reachable while a user satp is active; those clones are private
// because user mappings are added to the same low-half slots afterwards.
//
// Locking: kernel_slot_lock serialises every kernel-half top-level entry
// mutation (create's copy+link, publish, unlink, migrate, and unmap's table
// release).  Low-half work uses the map's own _lock.  The two locks are never
// held together, so there is no ordering rule between them.

namespace astia::arch {
    namespace {
        constexpr usz table_entries  = 1024;
        constexpr usz table_capacity = 128;
        constexpr u64 table_bytes    = table_entries * sizeof(u32);

        constexpr usz level1_shift = 22;
        constexpr usz level0_shift = 12;

        constexpr u32 pte_valid    = 1u << 0;
        constexpr u32 pte_read     = 1u << 1;
        constexpr u32 pte_write    = 1u << 2;
        constexpr u32 pte_execute  = 1u << 3;
        constexpr u32 pte_user     = 1u << 4;
        constexpr u32 pte_global   = 1u << 5;
        constexpr u32 pte_accessed = 1u << 6;
        constexpr u32 pte_dirty    = 1u << 7;

        constexpr u32 pte_address_mask = 0xfffffc00u;
        constexpr u64 page_block_mask  = (u64{1} << level0_shift) - 1;
        constexpr u64 mega_block_mask  = (u64{1} << level1_shift) - 1;

        constexpr u64 max_virtual_address  = 0xffffffffull;
        constexpr u64 max_physical_address = 0xffffffffull;
        constexpr u32 satp_mode_sv32       = 1;

        /// First top-level slot of the kernel half.  Sv32 keeps the
        /// supervisor in the upper 2 GiB (bit 31), so this is exactly half
        /// the table and matches the riscv32 user layout's 0x80000000
        /// address_limit.  This port is identity mapped (kernel_base is 0),
        /// so the split comes from the Sv32 address-space convention, not
        /// from the direct-map base.  A constexpr function keeps it a
        /// constant expression with no namespace-scope dynamic
        /// initialization.
        /// First top-level slot of the PCIe MMIO32 window (0x40000000).
        /// The user layout keeps every user window below it, so this slot
        /// and everything above it is kernel-owned: drivers map BARs there
        /// at probe time, after children exist.
        [[nodiscard]] constexpr usz pci_split_slot() {
#if defined(ASTIA_HOST_TEST)
            // The host test builds against the host port's headers, so it
            // pins the value the riscv32 layout defines.
            return 0x40000000u >> level1_shift;
#else
            static_assert((0x40000000ull >> level1_shift) ==
                              (user_layout_policy::pci_mmio_base >> level1_shift),
                          "pci_split_slot must follow the riscv32 PCI MMIO window");

            return static_cast<usz>(user_layout_policy::pci_mmio_base >> level1_shift);
#endif
        }

        /// Slots whose top-level entry is shared with the kernel and must be
        /// copied, published and released as one: the PCIe MMIO window and
        /// the whole supervisor half.
        [[nodiscard]] constexpr bool is_shared_slot(usz slot) {
            return slot >= pci_split_slot();
        }

        struct table_arena {
            alignas(4096) u32 entries[table_capacity][table_entries]{};
            usz free[table_capacity]{};
            usz free_count = 0;
            usz used       = 0;
        };

        table_arena arena;

        core::spinlock kernel_slot_lock;

        [[nodiscard]] paddr_t table_frame(usz index) {
            return reinterpret_cast<paddr_t>(arena.entries[index]);
        }

        [[nodiscard]] usz table_index(paddr_t frame) {
            const paddr_t base = reinterpret_cast<paddr_t>(arena.entries);
            const paddr_t end  = base + sizeof(arena.entries);

            if (frame < base || frame >= end)
                return table_capacity;

            const paddr_t offset = frame - base;

            if ((offset % table_bytes) != 0)
                return table_capacity;

            return offset / table_bytes;
        }

        [[nodiscard]] paddr_t alloc_table() {
#if defined(ASTIA_RISCV32_GENERIC)
            if (mm::kernel_frames().initialized()) {
                const paddr_t frame =
                    mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

                return frame == mm::allocator::invalid_frame ? 0 : frame;
            }
#endif

            usz index = 0;

            if (arena.free_count != 0)
                index = arena.free[--arena.free_count];
            else if (arena.used < table_capacity)
                index = arena.used++;
            else
                return 0;

            u32* table = arena.entries[index];

            for (usz entry = 0; entry < table_entries; ++entry) {
                table[entry] = 0;
            }

            return table_frame(index);
        }

        void release_table(paddr_t frame) {
            const usz index = table_index(frame);
            if (index < table_capacity) {
                if (arena.free_count < table_capacity)
                    arena.free[arena.free_count++] = index;

                return;
            }

#if defined(ASTIA_RISCV32_GENERIC)
            mm::kernel_frames().release(frame);
#endif
        }

        [[nodiscard]] u32* table_pointer(paddr_t phys) {
            return reinterpret_cast<u32*>(static_cast<usz>(phys));
        }

        [[nodiscard]] constexpr usz level1_index(vaddr_t virt) {
            return static_cast<usz>((virt >> level1_shift) & (table_entries - 1));
        }

        [[nodiscard]] constexpr usz level0_index(vaddr_t virt) {
            return static_cast<usz>((virt >> level0_shift) & (table_entries - 1));
        }

        [[nodiscard]] constexpr bool is_valid(u32 entry) {
            return (entry & pte_valid) != 0;
        }

        [[nodiscard]] constexpr bool is_table(u32 entry) {
            return is_valid(entry) && (entry & (pte_read | pte_write | pte_execute)) == 0;
        }

        [[nodiscard]] constexpr bool is_leaf(u32 entry) {
            return is_valid(entry) && (entry & (pte_read | pte_execute)) != 0;
        }

        /// Physical address encoded in a PTE's PPN field: PPN << 12.
        [[nodiscard]] constexpr u64 entry_physical(u32 entry) {
            return static_cast<u64>(entry & pte_address_mask) << 2;
        }

        /// PTE address field for a physical address (PPN << 10).
        [[nodiscard]] constexpr u32 pte_address(u64 physical) {
            return static_cast<u32>((physical >> level0_shift) << 10) & pte_address_mask;
        }

        [[nodiscard]] bool table_empty(const u32* table) {
            for (usz index = 0; index < table_entries; ++index) {
                if (is_valid(table[index]))
                    return false;
            }

            return true;
        }

        /// Release the tables of one map below `slot_limit`.  A child map
        /// passes pci_split_slot(): its PCI-window and kernel-half top-level
        /// entries are shared with the kernel map, which is the only owner
        /// that releases them.  The root map passes table_entries and
        /// releases everything.
        void release_table_tree(paddr_t frame, usz level, usz slot_limit) {
            if (level < 1) {
                const u32* table = table_pointer(frame);

                for (usz index = 0; index < table_entries; ++index) {
                    if (level == 0 && index >= slot_limit)
                        continue;

                    const u32 entry = table[index];

                    if (is_table(entry))
                        release_table_tree(entry_physical(entry), level + 1,
                                           table_entries);
                }
            }

            if (level > 0)
                release_table(frame);
        }

        void release_map(paddr_t root, usz slot_limit = table_entries) {
            release_table_tree(root, 0, slot_limit);
            release_table(root);
        }

        [[nodiscard]] u32* ensure_table(u32& entry) {
            if (is_valid(entry)) {
                if (!is_table(entry))
                    return nullptr;

                return table_pointer(entry_physical(entry));
            }

            const paddr_t frame = alloc_table();
            if (frame == 0)
                return nullptr;

            entry = pte_address(frame) | pte_valid;

            return table_pointer(frame);
        }

        /// Replace a 4 MiB megapage leaf with a level-0 table of 4 KiB leaves
        /// that inherit the block's permission bits.
        [[nodiscard]] bool split_megapage(u32& block) {
            const vaddr_t base = entry_physical(block);

            const u32 inherited = block & ~pte_address_mask;

            const paddr_t frame = alloc_table();

            if (frame == 0)
                return false;

            u32* table = table_pointer(frame);

            for (usz index = 0; index < table_entries; ++index) {
                table[index] =
                    pte_address(base + (static_cast<u64>(index) << level0_shift)) |
                    inherited | pte_valid | pte_accessed | pte_dirty;
            }

            block = pte_address(frame) | pte_valid;

            return true;
        }

        [[nodiscard]] constexpr u32 leaf_attributes(page_flags flags) {
            const bool writable = has_flag(flags, page_flags::writable);
            const bool device   = has_flag(flags, page_flags::device);

            u32 attributes = pte_valid | pte_read | pte_accessed | pte_dirty;

            if (writable)
                attributes |= pte_write;

            if (!has_flag(flags, page_flags::no_execute) && !device)
                attributes |= pte_execute;

            if (has_flag(flags, page_flags::user))
                attributes |= pte_user;

            if (has_flag(flags, page_flags::global))
                attributes |= pte_global;

            return attributes;
        }

        enum class leaf_level {
            none,
            level1_block,
            level0_page,
        };

        [[nodiscard]] bool find_leaf(const page_map& map, vaddr_t virt, u32& leaf,
                                     leaf_level& level, bool& root_absent) {
            root_absent = false;
            level       = leaf_level::none;

            if (!map.valid() || virt > max_virtual_address)
                return false;

            const u32* level1 = table_pointer(map.root());

            const u32 entry1 = level1[level1_index(virt)];

            if (!is_valid(entry1)) {
                root_absent = true;

                return false;
            }

            if (is_leaf(entry1)) {
                leaf  = entry1;
                level = leaf_level::level1_block;

                return true;
            }

            const u32* level0 = table_pointer(entry_physical(entry1));

            const u32 entry0 = level0[level0_index(virt)];

            if (!is_leaf(entry0))
                return false;

            leaf  = entry0;
            level = leaf_level::level0_page;

            return true;
        }

        [[nodiscard]] constexpr vaddr_t block_offset(vaddr_t virt, leaf_level level) {
            switch (level) {
            case leaf_level::level1_block:
                return virt & mega_block_mask;
            case leaf_level::level0_page:
                return virt & page_block_mask;
            case leaf_level::none:
                break;
            }

            return 0;
        }

        [[nodiscard]] constexpr vaddr_t block_base(u32 leaf, leaf_level) {
            return entry_physical(leaf);
        }

        bool mmu_active = false;

        page_map kernel_map_storage;
    } // namespace

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent) {
        migrate_registry(other);

        other._root   = 0;
        other._parent = nullptr;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this != &other) {
            const usz slot_limit = _parent != nullptr ? pci_split_slot() : table_entries;

            unlink_from_parent();

            if (valid())
                release_map(_root, slot_limit);

            _root   = other._root;
            _parent = other._parent;

            migrate_registry(other);

            other._root   = 0;
            other._parent = nullptr;
        }

        return *this;
    }

    page_map::~page_map() {
        const usz slot_limit = _parent != nullptr ? pci_split_slot() : table_entries;

        unlink_from_parent();

        if (valid())
            release_map(_root, slot_limit);
    }

    page_map page_map::create(const page_map* parent) {
        const paddr_t frame = alloc_table();
        if (frame == 0)
            return page_map{};

        page_map map(frame, parent);

        if (parent != nullptr && parent->valid()) {
            // Copy and link in one critical section: a concurrent kernel-half
            // publication is then either copied here or delivered to the
            // already-linked child, never missed.
            arch::interrupt_spinlock_guard guard(kernel_slot_lock);

            u32* source      = table_pointer(parent->root());
            u32* destination = table_pointer(frame);

            const usz first_slot = parent == &kernel_map_storage ? 0 : pci_split_slot();

            for (usz slot = first_slot; slot < table_entries; ++slot) {
                if (is_shared_slot(slot)) {
                    // The shared half is shared by value: the child points at
                    // the kernel's own top-level table entry.  Leaf updates
                    // then propagate without a publication; only a new or
                    // released top-level entry needs one.
                    destination[slot] = source[slot];

                    continue;
                }

                // Low-half mappings are private snapshots: user mappings are
                // added to these slots afterwards, so they can never be
                // shared with the parent.
                if (!is_table(source[slot])) {
                    destination[slot] = source[slot];

                    continue;
                }

                const paddr_t child = alloc_table();
                if (child == 0)
                    return page_map{}; // ~page_map() releases this root's tables

                destination[slot] = pte_address(child) | pte_valid;

                const u32* from = table_pointer(entry_physical(source[slot]));
                u32*       to   = table_pointer(child);

                for (usz index = 0; index < table_entries; ++index) {
                    to[index] = from[index];
                }
            }

            if (parent->_first_child == nullptr) {
                const_cast<page_map*>(parent)->_first_child = &map;
            }
            else {
                page_map* sibling = const_cast<page_map*>(parent)->_first_child;

                while (sibling->_next_sibling != nullptr) {
                    sibling = sibling->_next_sibling;
                }

                sibling->_next_sibling = &map;
            }
        }

        return map;
    }

    void page_map::unlink_from_parent() {
        if (_parent == nullptr)
            return;

        arch::interrupt_spinlock_guard guard(kernel_slot_lock);

        page_map** link = &const_cast<page_map*>(_parent)->_first_child;

        while (*link != nullptr) {
            if (*link == this) {
                *link = _next_sibling;

                break;
            }

            link = &(*link)->_next_sibling;
        }

        _parent       = nullptr;
        _next_sibling = nullptr;
    }

    void page_map::migrate_registry(page_map& source) {
        arch::interrupt_spinlock_guard guard(kernel_slot_lock);

        _first_child  = source._first_child;
        _next_sibling = source._next_sibling;

        for (page_map* child = _first_child; child != nullptr;
             child           = child->_next_sibling) {
            child->_parent = this;
        }

        if (_parent != nullptr) {
            page_map** link = &const_cast<page_map*>(_parent)->_first_child;

            while (*link != nullptr) {
                if (*link == &source) {
                    *link = this;

                    break;
                }

                link = &(*link)->_next_sibling;
            }
        }

        source._first_child  = nullptr;
        source._next_sibling = nullptr;
    }

    bool page_map::slot_is_shared(usz slot) const {
        if (!is_shared_slot(slot) || !valid())
            return false;

        const u32 entry = table_pointer(_root)[slot];

        if (!is_valid(entry))
            return false;

        if (_parent != nullptr && _parent->valid() &&
            table_pointer(_parent->_root)[slot] == entry)
            return true;

        for (const page_map* child = _first_child; child != nullptr;
             child                 = child->_next_sibling) {
            if (child->valid() && table_pointer(child->_root)[slot] == entry)
                return true;
        }

        return false;
    }

    core::spinlock& page_map::table_lock(usz slot) {
        if (is_shared_slot(slot))
            return kernel_slot_lock;

        return _lock;
    }

    void page_map::publish_kernel_entry(usz slot, u64 entry) {
        arch::interrupt_spinlock_guard guard(table_lock(slot));

        publish_kernel_entry_locked(slot, entry);
    }

    void page_map::publish_kernel_entry_locked(usz slot, u64 entry) {
        u32* root = table_pointer(_root);

        root[slot] = static_cast<u32>(entry);

        for (page_map* child = _first_child; child != nullptr;
             child           = child->_next_sibling) {
            child->publish_kernel_entry_locked(slot, entry);
        }
    }

    namespace {
        /// Bytes from `page` to the end of its 4 MiB Sv32 slot when the whole
        /// slot is untranslated, for address_space::absent_slot_bytes.
        /// Read-only and racy by design: the placement caller holds
        /// _mmap_lock, so the top-level entry cannot change under it here.
        u64 absent_slot_bytes_of(const page_map& map, u64 page) {
            if (!map.valid())
                return 0;

            const usz slot = level1_index(page);

            if (is_valid(table_pointer(map.root())[slot]))
                return 0;

            // Sv32: one level-1 entry covers 4 MiB.
            return ((u64{slot} + 1) << 22) - page;
        }
    } // namespace

    bool page_map::map(vaddr_t virt, paddr_t phys, usz count, page_flags flags) {
        return detail::map_pages(*this, virt, phys, count, flags);
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (!valid() || virt > max_virtual_address || phys > max_physical_address)
            return false;

        // Kernel mappings are made on the kernel map (the registry root):
        // publication only propagates downward, so mapping a kernel page
        // through a child would desynchronise the parent and its siblings.
        // Low-half supervisor windows (devices, heap) must be eagerly mapped
        // at boot, before the first child exists: slots below the split are
        // private snapshots and are never published, so a new low-half
        // supervisor mapping added later is invisible to existing address
        // spaces by design.

        const usz slot = level1_index(virt);

        arch::interrupt_spinlock_guard guard(table_lock(slot));

        u32* level1 = table_pointer(_root);

        u32& entry1 = level1[slot];

        const u32 previous = entry1;

        if (is_leaf(entry1)) {
            if (!split_megapage(entry1))
                return false;
        }

        u32* level0 = ensure_table(entry1);
        if (level0 == nullptr)
            return false;

        level0[level0_index(virt)] = pte_address(phys) | leaf_attributes(flags);

        // A new top-level table (or a split megapage) changed the shared
        // entry itself; every child must point at it.  Leaf updates inside an
        // already shared table need no publication.
        if (is_shared_slot(slot) && entry1 != previous)
            publish_kernel_entry_locked(slot, entry1);

        invalidate(virt);

        return true;
    }

    bool page_map::map_large_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        constexpr u64 block = 0x200000;

        if (!valid() || virt > max_virtual_address || phys > max_physical_address ||
            (virt & (block - 1)) != 0 || (phys & (block - 1)) != 0)
            return false;

        if (phys > max_physical_address - (block - 1))
            return false;

        // Sv32 has no 2 MiB leaf; the shared API contract is satisfied by
        // mapping the 512 base pages the block covers.
        for (u64 offset = 0; offset < block; offset += mm::page_size) {
            if (!map_base_page(virt + offset, phys + offset, flags))
                return false;
        }

        return true;
    }

    bool page_map::unmap(vaddr_t virt) {
        if (!valid() || virt > max_virtual_address)
            return false;

        const usz slot = level1_index(virt);

        arch::interrupt_spinlock_guard guard(table_lock(slot));

        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return false;

        u32* level1 = table_pointer(_root);

        if (level == leaf_level::level1_block) {
            if (block_offset(virt, level) != 0)
                return false;

            // A kernel megapage is shared by value across the registry: a
            // child must not clear its private copy - the parent and the
            // siblings would keep the entry, and the publication would only
            // reach its own descendants.  Only the root unmaps it.
            if (is_shared_slot(slot) && _parent != nullptr && slot_is_shared(slot))
                return false;

            level1[slot] = 0;

            if (is_shared_slot(slot))
                publish_kernel_entry_locked(slot, 0);

            invalidate(virt);

            return true;
        }

        u32* level0 = table_pointer(entry_physical(level1[slot]));

        level0[level0_index(virt)] = 0;

        const bool release0 = table_empty(level0);

        // A shared top-level entry is collectively owned: leave it (and the
        // now-empty table) alone, another map may still walk it.  The root
        // map has no parent, but its children may share the entry with it.
        if (release0 && !(is_shared_slot(slot) && slot_is_shared(slot))) {
            level1[slot] = 0;

            if (is_shared_slot(slot))
                publish_kernel_entry_locked(slot, 0);

            invalidate(virt);
            release_table(reinterpret_cast<paddr_t>(level0));

            return true;
        }

        invalidate(virt);

        return true;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        if (!valid() || virt > max_virtual_address || (virt & (mm::page_size - 1)) != 0)
            return false;

        const usz slot = level1_index(virt);

        arch::interrupt_spinlock_guard guard(table_lock(slot));

        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent) ||
            level != leaf_level::level0_page)
            return false;

        const u32* level1 = table_pointer(_root);

        const u32 entry1 = level1[slot];

        u32* level0 = table_pointer(entry_physical(entry1));

        level0[level0_index(virt)] =
            pte_address(entry_physical(leaf)) | leaf_attributes(flags);

        invalidate(virt);

        return true;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent)) {
            // Only kernel-half entries are shared with the parent; a low-half
            // snapshot must not resolve through it (the child's satp cannot).
            if (root_absent && _parent != nullptr && is_shared_slot(level1_index(virt)))
                return _parent->translate(virt);

            return invalid;
        }

        return block_base(leaf, level) + block_offset(virt, level);
    }

    bool page_map::writable(vaddr_t virt) const {
        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return root_absent && _parent != nullptr &&
                   is_shared_slot(level1_index(virt)) && _parent->writable(virt);

        return (leaf & pte_write) != 0;
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return root_absent && _parent != nullptr &&
                   is_shared_slot(level1_index(virt)) && _parent->user_accessible(virt);

        return (leaf & pte_user) != 0;
    }

    bool page_map::executable(vaddr_t virt) const {
        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return root_absent && _parent != nullptr &&
                   is_shared_slot(level1_index(virt)) && _parent->executable(virt);

        return (leaf & pte_execute) != 0;
    }

    void page_map::activate() const {
        if (!valid())
            return;

#ifdef ASTIA_HOST_TEST
        // The host has no satp: tests select maps through the host model
        // instead (host_page_map_*), so activation is a no-op here.
        return;
#else
        const u32 satp = (satp_mode_sv32 << 31) | static_cast<u32>(_root >> 12);

        riscv32::csr::write_satp(satp);
        riscv32::csr::fence_vma();

        mmu_active = true;
#endif
    }

    void page_map::invalidate(vaddr_t virt) {
        if (!mmu_active)
            return;

#ifdef ASTIA_HOST_TEST
        (void) virt;
#else
        const u32 address = static_cast<u32>(virt);

        __asm__ volatile("sfence.vma %0, zero" : : "r"(address) : "memory");
#endif
    }

    page_map* kernel_page_map() {
        return &kernel_map_storage;
    }

    u64 absent_slot_bytes(const void* native, u64 virt) {
        if (native == nullptr)
            return 0;

        return absent_slot_bytes_of(*static_cast<const page_map*>(native), virt);
    }
} // namespace astia::arch

// Early-boot identity map used by the RISC-V bring-up stage before the generic
// page_map API is initialized.
namespace astia::arch::riscv32::page_map {
    namespace {
        constexpr u32 entries             = 1024;
        constexpr u32 entry_size          = 4;
        constexpr u32 table_size          = entries * entry_size;
        constexpr u32 megapage_shift      = 22;
        constexpr u32 megapage_index_mask = entries - 1;
        constexpr u32 page_shift          = 12;
        constexpr u32 satp_mode_sv32      = 1;

        constexpr u32 pte_valid    = 1u << 0;
        constexpr u32 pte_read     = 1u << 1;
        constexpr u32 pte_write    = 1u << 2;
        constexpr u32 pte_execute  = 1u << 3;
        constexpr u32 pte_global   = 1u << 5;
        constexpr u32 pte_accessed = 1u << 6;
        constexpr u32 pte_dirty    = 1u << 7;

        // Read/write device memory (UART, PLIC, CLINT): never executable.
        constexpr u32 device_flags =
            pte_valid | pte_read | pte_write | pte_accessed | pte_dirty;
        // Normal RAM: read/write/execute, global.
        constexpr u32 normal_flags = pte_valid | pte_read | pte_write | pte_execute |
                                     pte_global | pte_accessed | pte_dirty;

        alignas(table_size) u32 root_table[entries]{};

        [[nodiscard]] u32 satp_value() {
            const u32 root_ppn =
                static_cast<u32>(reinterpret_cast<usz>(root_table)) >> page_shift;

            return (satp_mode_sv32 << 31) | root_ppn;
        }
    } // namespace

    void map_megapage(u32 virtual_address, u32 physical_address, u32 flags) {
        // A megapage leaf must be 4 MiB aligned in both dimensions.
        if (((virtual_address | physical_address) & (megapage_size - 1)) != 0)
            return;

        const u32 index = (virtual_address >> megapage_shift) & megapage_index_mask;
        const u32 ppn   = physical_address >> page_shift;

        root_table[index] = (ppn << 10) | flags;
    }

    bool enable_identity(u64 ram_base, u64 ram_size) {
        constexpr u64 address_space_size = u64{1} << 32;

        if (ram_size == 0 || ram_base % megapage_size != 0 ||
            ram_base >= address_space_size || ram_size > address_space_size - ram_base)
            return false;

        const u64 ram_end = ram_base + ram_size;

        // Rebuild from a clean root so a second call cannot keep stale leaves.
        for (u32 index = 0; index < entries; ++index) {
            root_table[index] = 0;
        }

        // Every device window below RAM (CLINT, PLIC, UART, PCIe) is
        // identity-mapped as device memory.
        for (u64 address = 0; address < ram_base; address += megapage_size) {
            map_megapage(static_cast<u32>(address), static_cast<u32>(address),
                         device_flags);
        }

        // RAM is normal memory; map every megapage the window touches.
        for (u64 address = ram_base; address < ram_end; address += megapage_size) {
            map_megapage(static_cast<u32>(address), static_cast<u32>(address),
                         normal_flags);
        }

#ifdef ASTIA_HOST_TEST
        // No satp on the host; keep satp_value referenced so the helper is
        // still checked by the compiler.
        (void) satp_value();
#else
        csr::write_satp(satp_value());
        csr::fence_vma();
#endif

        return true;
    }
} // namespace astia::arch::riscv32::page_map
