#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>

#if defined(ASTIA_RISCV64_GENERIC)
#include <astia/mm/frame/allocator.hpp>
#endif

#include "csr.hpp"

// Sv39 implementation of the shared page_map API for the RISC-V port.
//
// Table frames come from the generic frame allocator once it is live; the
// static bounded arena only serves the early kernel map built before frames
// exist.  Both paths are behind the shared page_map API.
//
// Sv39 splits at slot 256: slots 0..255 are the kernel's identity-mapped low
// half (RAM at 0x80000000, devices below it, the heap window) and are shared
// with every child address space; slots 256..511 are the private high-half
// user space.

namespace astia::arch {
    namespace {
        constexpr usz table_entries  = 512;
        constexpr usz table_capacity = 64;
        constexpr u64 table_bytes    = table_entries * sizeof(u64);

        constexpr usz level2_shift = 30;
        constexpr usz level1_shift = 21;
        constexpr usz level0_shift = 12;

        constexpr u64 pte_valid    = 1ull << 0;
        constexpr u64 pte_read     = 1ull << 1;
        constexpr u64 pte_write    = 1ull << 2;
        constexpr u64 pte_execute  = 1ull << 3;
        constexpr u64 pte_user     = 1ull << 4;
        constexpr u64 pte_global   = 1ull << 5;
        constexpr u64 pte_accessed = 1ull << 6;
        constexpr u64 pte_dirty    = 1ull << 7;

        constexpr u64 pte_address_mask = 0x003ffffffffffc00ull;
        constexpr u64 block_1g_mask    = ~((u64{1} << level2_shift) - 1);
        constexpr u64 block_2m_mask    = ~((u64{1} << level1_shift) - 1);

        /// Sv39 canonical address: bits 63:39 replicate bit 38, so both the
        /// low identity half and the high kernel half are valid.
        [[nodiscard]] constexpr bool canonical(vaddr_t virt) {
            const u64 sign_mask = ~((u64{1} << 39) - 1);
            const u64 sign_bits = ((virt >> 38) & 1) != 0 ? sign_mask : 0;

            return (virt & sign_mask) == sign_bits;
        }

        constexpr u64 satp_mode_sv39 = 8;

        /// Sv39 split: the low half (slots 0..255) is the kernel's identity
        /// map and is shared with every child address space; the high half is
        /// private user space.
        constexpr usz kernel_split_slot = 256;

        /// Early-boot fallback only: the kernel map is built before the frame
        /// allocator exists.  The build is single-threaded then, so the free
        /// list is deliberately unlocked; exhausting the arena fails the
        /// mapping (alloc_table returns 0).
        struct table_arena {
            alignas(4096) u64 entries[table_capacity][table_entries]{};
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
#if defined(ASTIA_RISCV64_GENERIC)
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

            u64* table = arena.entries[index];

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

#if defined(ASTIA_RISCV64_GENERIC)
            mm::kernel_frames().release(frame);
#endif
        }

        [[nodiscard]] u64* table_pointer(paddr_t phys) {
            return reinterpret_cast<u64*>(phys);
        }

        [[nodiscard]] constexpr usz level2_index(vaddr_t virt) {
            return (virt >> level2_shift) & (table_entries - 1);
        }

        [[nodiscard]] constexpr usz level1_index(vaddr_t virt) {
            return (virt >> level1_shift) & (table_entries - 1);
        }

        [[nodiscard]] constexpr usz level0_index(vaddr_t virt) {
            return (virt >> level0_shift) & (table_entries - 1);
        }

        [[nodiscard]] constexpr bool is_valid(u64 entry) {
            return (entry & pte_valid) != 0;
        }

        [[nodiscard]] constexpr bool is_table(u64 entry) {
            return is_valid(entry) && (entry & (pte_read | pte_write | pte_execute)) == 0;
        }

        [[nodiscard]] constexpr bool is_leaf(u64 entry) {
            return is_valid(entry) && (entry & (pte_read | pte_execute)) != 0;
        }

        /// Physical address encoded in a PTE's PPN field.
        [[nodiscard]] constexpr u64 entry_physical(u64 entry) {
            return (entry & pte_address_mask) << 2;
        }

        /// PTE address field for a physical address (PPN << 10).
        [[nodiscard]] constexpr u64 pte_address(u64 physical) {
            return (physical >> 12) << 10;
        }

        [[nodiscard]] bool table_empty(const u64* table) {
            for (usz index = 0; index < table_entries; ++index) {
                if (is_valid(table[index]))
                    return false;
            }

            return true;
        }

        /// Release the tables of one map.  `first_slot` protects the kernel
        /// half of a child map: those top-level tables belong to the kernel
        /// map and are only released by the map that owns them (the root).
        void release_table_tree(paddr_t frame, usz level, usz first_slot) {
            if (level < 2) {
                const u64* table = table_pointer(frame);

                for (usz index = 0; index < table_entries; ++index) {
                    if (level == 0 && index < first_slot)
                        continue;

                    const u64 entry = table[index];

                    if (is_table(entry))
                        release_table_tree(entry_physical(entry), level + 1, 0);
                }
            }

            if (level > 0)
                release_table(frame);
        }

        void release_map(paddr_t root, usz first_slot) {
            release_table_tree(root, 0, first_slot);
            release_table(root);
        }

        [[nodiscard]] u64* ensure_table(u64& entry) {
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

        /// Replace a 1 GiB leaf with a level-1 table of 2 MiB leaves that
        /// inherit the block's permission bits.
        [[nodiscard]] bool split_1g(u64& block) {
            const vaddr_t base = entry_physical(block);

            const u64 inherited = block & ~pte_address_mask;

            const paddr_t frame = alloc_table();

            if (frame == 0)
                return false;

            u64* table = table_pointer(frame);

            for (usz index = 0; index < table_entries; ++index) {
                table[index] = pte_address(base + (index << level1_shift)) | inherited |
                               pte_valid | pte_accessed | pte_dirty;
            }

            block = pte_address(frame) | pte_valid;

            return true;
        }

        /// Replace a 2 MiB leaf with a level-0 table of 4 KiB leaves that
        /// inherit the block's permission bits.
        [[nodiscard]] bool split_2m(u64& block) {
            const vaddr_t base = entry_physical(block);

            const u64 inherited = block & ~pte_address_mask;

            const paddr_t frame = alloc_table();

            if (frame == 0)
                return false;

            u64* table = table_pointer(frame);

            for (usz index = 0; index < table_entries; ++index) {
                table[index] = pte_address(base + (index << level0_shift)) | inherited |
                               pte_valid | pte_accessed | pte_dirty;
            }

            block = pte_address(frame) | pte_valid;

            return true;
        }

        [[nodiscard]] constexpr u64 leaf_attributes(page_flags flags) {
            const bool writable = has_flag(flags, page_flags::writable);
            const bool device   = has_flag(flags, page_flags::device);

            u64 attributes = pte_valid | pte_read | pte_accessed | pte_dirty;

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
            level2_block,
            level1_block,
            level0_page,
        };

        [[nodiscard]] bool find_leaf(const page_map& map, vaddr_t virt, u64& leaf,
                                     leaf_level& level, bool& root_absent) {
            root_absent = false;
            level       = leaf_level::none;

            if (!map.valid() || !canonical(virt))
                return false;

            const u64* level2 = table_pointer(map.root());

            const u64 entry2 = level2[level2_index(virt)];

            if (!is_valid(entry2)) {
                root_absent = true;

                return false;
            }

            if (is_leaf(entry2)) {
                leaf  = entry2;
                level = leaf_level::level2_block;

                return true;
            }

            const u64* level1 = table_pointer(entry_physical(entry2));

            const u64 entry1 = level1[level1_index(virt)];

            if (!is_valid(entry1))
                return false;

            if (is_leaf(entry1)) {
                leaf  = entry1;
                level = leaf_level::level1_block;

                return true;
            }

            const u64* level0 = table_pointer(entry_physical(entry1));

            const u64 entry0 = level0[level0_index(virt)];

            if (!is_leaf(entry0))
                return false;

            leaf  = entry0;
            level = leaf_level::level0_page;

            return true;
        }

        [[nodiscard]] constexpr vaddr_t block_offset(vaddr_t virt, leaf_level level) {
            switch (level) {
            case leaf_level::level2_block:
                return virt & (block_1g_mask ^ ~u64{0});
            case leaf_level::level1_block:
                return virt & (block_2m_mask ^ ~u64{0});
            case leaf_level::level0_page:
                return virt & (mm::page_size - 1);
            case leaf_level::none:
                break;
            }

            return 0;
        }

        [[nodiscard]] constexpr vaddr_t block_base(u64 leaf, leaf_level) {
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
            if (valid())
                release_map(_root, _parent != nullptr ? kernel_split_slot : 0);

            unlink_from_parent();

            _root   = other._root;
            _parent = other._parent;

            migrate_registry(other);

            other._root   = 0;
            other._parent = nullptr;
        }

        return *this;
    }

    page_map::~page_map() {
        const usz first_slot = _parent != nullptr ? kernel_split_slot : 0;

        unlink_from_parent();

        if (valid())
            release_map(_root, first_slot);
    }

    page_map page_map::create(const page_map* parent) {
        const paddr_t frame = alloc_table();
        if (frame == 0)
            return page_map{};

        page_map map(frame, parent);

        if (parent != nullptr && parent->valid()) {
            // Copy and link in one critical section: a concurrent kernel-half
            // publication is then either copied here or delivered to the
            // already-linked child, never missed.  The kernel half is shared
            // by value - the child root points at the kernel's own tables -
            // while the user half stays private.
            arch::interrupt_spinlock_guard guard(kernel_slot_lock);

            u64* source      = table_pointer(parent->root());
            u64* destination = table_pointer(frame);

            for (usz slot = 0; slot < kernel_split_slot; ++slot) {
                destination[slot] = source[slot];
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
        if (slot >= kernel_split_slot || !valid())
            return false;

        const u64 entry = table_pointer(_root)[slot];
        if (entry == 0)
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
        if (slot < kernel_split_slot)
            return kernel_slot_lock;

        return _lock;
    }

    void page_map::publish_kernel_entry(usz slot, u64 entry) {
        arch::interrupt_spinlock_guard guard(table_lock(slot));

        publish_kernel_entry_locked(slot, entry);
    }

    void page_map::publish_kernel_entry_locked(usz slot, u64 entry) {
        u64* root = table_pointer(_root);

        root[slot] = entry;

        for (page_map* child = _first_child; child != nullptr;
             child           = child->_next_sibling) {
            child->publish_kernel_entry_locked(slot, entry);
        }
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz count, page_flags flags) {
        return detail::map_pages(*this, virt, phys, count, flags);
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (!valid() || !canonical(virt) || phys > pte_address_mask)
            return false;

        const usz slot = level2_index(virt);

        if (_parent != nullptr && slot < kernel_split_slot)
            return false;

        arch::interrupt_spinlock_guard guard(table_lock(slot));

        u64* level2 = table_pointer(_root);

        const u64 previous = level2[slot];

        if (is_leaf(level2[slot])) {
            if (!split_1g(level2[slot]))
                return false;
        }

        u64* level1 = ensure_table(level2[slot]);
        if (level1 == nullptr)
            return false;

        if (is_leaf(level1[level1_index(virt)])) {
            if (!split_2m(level1[level1_index(virt)]))
                return false;
        }

        u64* level0 = ensure_table(level1[level1_index(virt)]);
        if (level0 == nullptr)
            return false;

        level0[level0_index(virt)] = pte_address(phys) | leaf_attributes(flags);

        // A new top-level table (or a split gigapage) changed the shared
        // entry itself; leaf updates inside a shared table need no publish.
        if (slot < kernel_split_slot && level2[slot] != previous)
            publish_kernel_entry_locked(slot, level2[slot]);

        invalidate(virt);

        return true;
    }

    bool page_map::map_large_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (!valid() || !canonical(virt) || phys > pte_address_mask ||
            (virt & (block_2m_mask ^ ~u64{0})) != 0 ||
            (phys & (block_2m_mask ^ ~u64{0})) != 0)
            return false;

        const usz slot = level2_index(virt);

        if (_parent != nullptr && slot < kernel_split_slot)
            return false;

        arch::interrupt_spinlock_guard guard(table_lock(slot));

        u64* level2 = table_pointer(_root);

        const u64 previous = level2[slot];

        if (is_leaf(level2[slot])) {
            if (!split_1g(level2[slot]))
                return false;
        }

        u64* level1 = ensure_table(level2[slot]);
        if (level1 == nullptr)
            return false;

        if (slot < kernel_split_slot && level2[slot] != previous)
            publish_kernel_entry_locked(slot, level2[slot]);

        u64& entry = level1[level1_index(virt)];

        if (is_table(entry))
            return false;

        entry = pte_address(phys) | leaf_attributes(flags);

        invalidate(virt);

        return true;
    }

    bool page_map::unmap(vaddr_t virt) {
        if (!valid() || !canonical(virt))
            return false;

        const usz slot = level2_index(virt);

        if (_parent != nullptr && slot < kernel_split_slot)
            return false;

        arch::interrupt_spinlock_guard guard(table_lock(slot));

        u64 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return false;

        u64* level2 = table_pointer(_root);

        if (level == leaf_level::level2_block) {
            if (block_offset(virt, level) != 0)
                return false;

            level2[slot] = 0;

            if (slot < kernel_split_slot)
                publish_kernel_entry_locked(slot, 0);

            invalidate(virt);

            return true;
        }

        u64* level1 = table_pointer(entry_physical(level2[slot]));

        const usz index1 = level1_index(virt);

        if (level == leaf_level::level1_block) {
            if (block_offset(virt, level) != 0) {
                if (!split_2m(level1[index1]))
                    return false;
            }
            else {
                level1[index1] = 0;

                if (table_empty(level1) &&
                    !(slot < kernel_split_slot && slot_is_shared(slot))) {
                    level2[slot] = 0;

                    if (slot < kernel_split_slot)
                        publish_kernel_entry_locked(slot, 0);

                    invalidate(virt);

                    release_table(reinterpret_cast<paddr_t>(level1));

                    return true;
                }

                invalidate(virt);

                return true;
            }
        }

        u64* level0 = table_pointer(entry_physical(level1[index1]));

        level0[level0_index(virt)] = 0;

        const bool release0 = table_empty(level0);

        if (release0)
            level1[index1] = 0;

        const bool release1 = release0 && table_empty(level1);
        const bool shared   = slot < kernel_split_slot && slot_is_shared(slot);

        // A shared kernel entry is collectively owned: leave it (and the
        // now-empty tables) in place, another map may still walk it.
        if (release1 && !shared) {
            level2[slot] = 0;

            if (slot < kernel_split_slot)
                publish_kernel_entry_locked(slot, 0);
        }

        invalidate(virt);

        if (release0 && !shared) {
            release_table(reinterpret_cast<paddr_t>(level0));

            if (release1)
                release_table(reinterpret_cast<paddr_t>(level1));
        }

        return true;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        if (!valid() || !canonical(virt) || (virt & (mm::page_size - 1)) != 0)
            return false;

        if (_parent != nullptr && level2_index(virt) < kernel_split_slot)
            return false;

        arch::interrupt_spinlock_guard guard(table_lock(level2_index(virt)));

        u64 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent) ||
            level != leaf_level::level0_page)
            return false;

        const u64* level2 = table_pointer(_root);

        const u64 entry2 = level2[level2_index(virt)];

        u64* level1 = table_pointer(entry_physical(entry2));

        const u64 entry1 = level1[level1_index(virt)];

        u64* level0 = table_pointer(entry_physical(entry1));

        level0[level0_index(virt)] =
            pte_address(entry_physical(leaf)) | leaf_attributes(flags);

        invalidate(virt);

        return true;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        u64 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent)) {
            // Only shared kernel slots may consult the parent; the user
            // half is private to this map.
            if (root_absent && _parent != nullptr &&
                level2_index(virt) < kernel_split_slot)
                return _parent->translate(virt);

            return invalid;
        }

        return block_base(leaf, level) + block_offset(virt, level);
    }

    bool page_map::writable(vaddr_t virt) const {
        u64 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return root_absent && _parent != nullptr &&
                   level2_index(virt) < kernel_split_slot && _parent->writable(virt);

        return (leaf & pte_write) != 0;
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        u64 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return root_absent && _parent != nullptr &&
                   level2_index(virt) < kernel_split_slot &&
                   _parent->user_accessible(virt);

        return (leaf & pte_user) != 0;
    }

    bool page_map::executable(vaddr_t virt) const {
        u64 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return root_absent && _parent != nullptr &&
                   level2_index(virt) < kernel_split_slot && _parent->executable(virt);

        return (leaf & pte_execute) != 0;
    }

    void page_map::activate() const {
        if (!valid())
            return;

#ifdef ASTIA_HOST_TEST
        return;
#else
        const u64 satp = (satp_mode_sv39 << 60) | (_root >> 12);

        riscv64::csr::write_satp(satp);
        riscv64::csr::fence_vma();

        mmu_active = true;
#endif
    }

    void page_map::invalidate(vaddr_t virt) {
        if (!mmu_active)
            return;

#ifdef ASTIA_HOST_TEST
        (void) virt;
#else
        __asm__ volatile("sfence.vma %0, zero" : : "r"(virt) : "memory");
#endif
    }

    page_map* kernel_page_map() {
        return &kernel_map_storage;
    }
} // namespace astia::arch

// Early-boot identity map used by the RISC-V bring-up stage before the generic
// page_map API is initialized.
namespace astia::arch::riscv64::page_map {
    namespace {
        constexpr u64 entries             = 512;
        constexpr u64 entry_size          = 8;
        constexpr u64 table_size          = entries * entry_size;
        constexpr u64 gigapage_shift      = 30;
        constexpr u64 gigapage_index_mask = entries - 1;
        constexpr u64 megapage_shift      = 21;
        constexpr u64 page_shift          = 12;
        constexpr u64 satp_mode_sv39      = 8;

        /// Sv39's low half ends at bit 38.  The root index wraps every
        /// 512 GiB, so a window reaching past this limit would overwrite the
        /// private user half (slots 256..511).
        constexpr u64 identity_limit = u64{1} << 38;

        constexpr u64 pte_valid    = 1u << 0;
        constexpr u64 pte_read     = 1u << 1;
        constexpr u64 pte_write    = 1u << 2;
        constexpr u64 pte_execute  = 1u << 3;
        constexpr u64 pte_global   = 1u << 5;
        constexpr u64 pte_accessed = 1u << 6;
        constexpr u64 pte_dirty    = 1u << 7;

        constexpr u64 device_flags =
            pte_valid | pte_read | pte_write | pte_accessed | pte_dirty;
        constexpr u64 normal_flags = pte_valid | pte_read | pte_write | pte_execute |
                                     pte_global | pte_accessed | pte_dirty;

        alignas(table_size) u64 root_table[entries]{};

        /// Level-1 table for the final, only partly RAM-backed gigapage.
        alignas(table_size) u64 tail_table[entries]{};

        [[nodiscard]] u64 satp_value() {
            return (satp_mode_sv39 << 60) |
                   (reinterpret_cast<u64>(root_table) >> page_shift);
        }

        /// PTE address field for a physical address (PPN << 10).
        [[nodiscard]] constexpr u64 pte_address(u64 physical) {
            return (physical >> page_shift) << 10;
        }
    } // namespace

#if defined(ASTIA_HOST_TEST)
    u64* root_table_entries() {
        return root_table;
    }
#endif

    bool map_gigapage(u64 virtual_address, u64 physical_address, u64 flags) {
        constexpr u64 gigapage_size = u64{1} << gigapage_shift;

        // A gigapage leaf must be 1 GiB aligned in both dimensions.
        if (((virtual_address | physical_address) & (gigapage_size - 1)) != 0)
            return false;

        const u64 index = (virtual_address >> gigapage_shift) & gigapage_index_mask;

        root_table[index] = pte_address(physical_address) | flags | pte_valid;

        return true;
    }

    bool enable_identity(u64 ram_base, u64 ram_size) {
        constexpr u64 gigapage_size = u64{1} << gigapage_shift;
        constexpr u64 megapage_size = u64{1} << megapage_shift;

        if ((ram_base % gigapage_size) != 0 || ram_size == 0)
            return false;

        // Reject windows that leave the identity half; this also rules out
        // ram_base + ram_size overflowing u64.
        if (ram_base >= identity_limit || ram_size > identity_limit - ram_base)
            return false;

        for (u64 address = 0; address < ram_base; address += gigapage_size) {
            if (!map_gigapage(address, address, device_flags))
                return false;
        }

        const u64 ram_end = ram_base + ram_size;

        u64 address = ram_base;

        for (; address + gigapage_size <= ram_end; address += gigapage_size) {
            if (!map_gigapage(address, address, normal_flags))
                return false;
        }

        if (address < ram_end) {
            // The last gigapage is only partly RAM: map the covered 2 MiB
            // megapages through a level-1 table and leave the rest of the
            // gigapage unmapped instead of claiming all of it as normal RAM.
            // A RAM end that is not 2 MiB aligned still maps its final
            // megapage whole.
            const u64 index = (address >> gigapage_shift) & gigapage_index_mask;

            root_table[index] =
                pte_address(reinterpret_cast<u64>(tail_table)) | pte_valid;

            for (u64 megapage = address; megapage < ram_end; megapage += megapage_size) {
                tail_table[(megapage >> megapage_shift) & (entries - 1)] =
                    pte_address(megapage) | normal_flags | pte_valid;
            }
        }

#ifdef ASTIA_HOST_TEST
        (void) satp_value();
#else
        csr::write_satp(satp_value());
        csr::fence_vma();
#endif

        return true;
    }
} // namespace astia::arch::riscv64::page_map
