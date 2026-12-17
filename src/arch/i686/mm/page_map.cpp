#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/mm/frame/allocator.hpp>

// 32-bit x86 two-level paging (Intel SDM Vol. 3A, "32-Bit Paging"):
//   virtual address = PD[31:22] PT[21:12] offset[11:0]
// Each table is 4 KiB holding 1024 four-byte entries; a directory entry's
// physical base lives in bits 31:12 (or 31:22 for a 4 MiB PSE page).
//
// This is the i686 implementation of the shared astia::arch::page_map
// declaration (<astia/arch/page_map.hpp>): the layout and semantics are
// arch-neutral, the entry encoding is not.  The M1 map is identity (see
// layout.cpp): tables and frames are reached at their physical addresses
// through the direct map, which is kernel_base + phys (zero offset today).
//
// Kernel-half slots are shared between address spaces through the
// parent/child registry.  Under the M1 identity layout the kernel lives in
// the low half, so the shared region starts at the 3 GiB slot and is empty
// until M2 moves the kernel to the high half.

namespace astia::arch {
    namespace {
        constexpr u32 entry_present       = 1u << 0;
        constexpr u32 entry_writable      = 1u << 1;
        constexpr u32 entry_user          = 1u << 2;
        constexpr u32 entry_write_through = 1u << 3;
        constexpr u32 entry_cache_disable = 1u << 4;
        constexpr u32 entry_huge          = 1u << 7;
        constexpr u32 entry_accessed      = 1u << 5;
        constexpr u32 entry_dirty         = 1u << 6;
        constexpr u32 entry_global        = 1u << 8;

        constexpr u32 address_mask = 0xFFFFF000u;

        constexpr usz entries_per_table = 1024;
        constexpr usz kernel_slot       = 0x300; // 0xC0000000 >> 22

        /// First top-level slot of the kernel's shared half.
        constexpr bool is_kernel_slot(usz slot) {
            return slot >= kernel_slot;
        }

        u32* table(u32 physical) {
            return reinterpret_cast<u32*>(static_cast<usz>(kernel_base + physical));
        }

        /// True when `slot` of `map` still points at the parent's page table:
        /// the child inherited the entry at create() (or a later kernel
        /// publish) and does not own the table frame.
        ///
        /// The comparison masks the CPU-managed Accessed/Dirty bits: they are
        /// set by the MMU on whichever root was walked last, so two roots
        /// pointing at the same table can differ by A alone.  Comparing raw
        /// entries made a shared table look privately owned and the destructor
        /// freed it (the kernel identity table was the victim).
        bool inherited(const page_map& map, usz slot) {
            constexpr u32 cpu_managed = entry_accessed | entry_dirty;

            const page_map* parent = map.parent();

            if (parent == nullptr || map.root() == 0 || parent->root() == 0)
                return false;

            const u32 entry = table(static_cast<u32>(map.root()))[slot] & ~cpu_managed;

            return (entry & entry_present) != 0 &&
                   entry ==
                       (table(static_cast<u32>(parent->root()))[slot] & ~cpu_managed);
        }

        u32 entry_flags(page_flags flags) {
            u32 bits = entry_present;

            if (has_flag(flags, page_flags::writable))
                bits |= entry_writable;

            if (has_flag(flags, page_flags::user))
                bits |= entry_user;

            if (has_flag(flags, page_flags::write_through))
                bits |= entry_write_through;

            if (has_flag(flags, page_flags::cache_disable))
                bits |= entry_cache_disable;

            if (has_flag(flags, page_flags::global))
                bits |= entry_global;

            // no_execute needs PAE + EFER.NXE; ignored on non-PAE.

            return bits;
        }

        bool table_empty(const u32* page_table) {
            for (usz index = 0; index < entries_per_table; ++index) {
                if ((page_table[index] & entry_present) != 0)
                    return false;
            }

            return true;
        }

        /// Page table for `slot`, cloned first when the entry is inherited
        /// from the parent.  A child must never modify a table the parent (or
        /// a sibling) still walks; the caller holds the slot's lock.
        u32* private_page_table(page_map& map, u32* root, usz slot) {
            const u32 entry = root[slot];

            if ((entry & entry_present) == 0 || (entry & entry_huge) != 0)
                return nullptr;

            if (!inherited(map, slot))
                return table(entry & address_mask);

            const u64 frame = mm::kernel_frames().alloc(1);

            if (frame == mm::allocator::invalid_frame)
                return nullptr;

            auto* fresh = table(static_cast<u32>(frame));

            __builtin_memcpy(fresh, table(entry & address_mask), mm::page_size);

            // The clone starts with the parent's flags; it is no longer
            // inherited once the root points at the private copy.
            root[slot] =
                (static_cast<u32>(frame) & address_mask) | (entry & ~address_mask);

            return fresh;
        }

        /// The kernel's installed address space, returned by
        /// kernel_page_map().
        page_map* installed_kernel_map = nullptr;

        /// Serialises the shared kernel-half slots across address spaces.
        core::spinlock kernel_slot_lock;

        /// This CPU's CR3, as a physical root.
        u32 active_root() {
            u32 value = 0;

            asm volatile("movl %%cr3, %0" : "=r"(value));

            return value & address_mask;
        }
    } // namespace

    page_map* kernel_page_map() {
        page_map* map = installed_kernel_map;

        // activate() records whichever map last loaded CR3, which may be a
        // process child.  The kernel map is the root of the map tree the
        // children are created from, so walk the parent links back to it.
        while (map != nullptr && map->parent() != nullptr) {
            map = const_cast<page_map*>(map->parent());
        }

        return map;
    }

    page_map::~page_map() {
        if (_root == 0 || _root == active_root())
            return;

        auto* root = table(_root);

        for (usz slot = 0; slot < entries_per_table; ++slot) {
            const u32 entry = root[slot];

            if ((entry & entry_present) == 0 || (entry & entry_huge) != 0)
                continue;

            // An inherited entry's table belongs to the parent: releasing it
            // would hand the kernel's page tables to the frame allocator.
            if (inherited(*this, slot))
                continue;

            mm::kernel_frames().release(entry & address_mask);
        }

        unlink_from_parent();

        mm::kernel_frames().release(_root);

        _root = 0;
    }

    page_map page_map::create(const page_map* parent) {
        const u64 frame = mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

        if (frame == mm::allocator::invalid_frame)
            return page_map{};

        page_map result{frame, parent};

        // A child starts out seeing the parent's whole address space.  Under
        // the high-half layout that is the kernel half; under the M1 identity
        // layout it is everything the kernel mapped, including the direct map
        // the kernel keeps executing through while a child's CR3 is loaded.
        // The entries are shared, not duplicated: map_4k() clones a table
        // before it modifies an inherited slot.
        if (parent != nullptr && parent->_root != 0) {
            auto* child_root  = table(static_cast<u32>(frame));
            auto* parent_root = table(parent->_root);

            for (usz slot = 0; slot < entries_per_table; ++slot) {
                child_root[slot] = parent_root[slot];
            }
        }

        return result;
    }

    page_map::page_map(page_map&& other) noexcept : _root(other._root) {
        other._root = 0;

        migrate_registry(other);
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this != &other) {
            unlink_from_parent();
            this->~page_map();

            _root = other._root;

            other._root = 0;

            migrate_registry(other);
        }

        return *this;
    }

    core::spinlock& page_map::table_lock(usz slot) {
        return is_kernel_slot(slot) ? kernel_slot_lock : _lock;
    }

    bool page_map::slot_is_shared(usz slot) const {
        return is_kernel_slot(slot);
    }

    void page_map::publish_kernel_entry(usz slot, u64 entry) {
        core::spinlock_guard guard(kernel_slot_lock);

        publish_kernel_entry_locked(slot, entry);
    }

    void page_map::publish_kernel_entry_locked(usz slot, u64 entry) {
        u32 previous = 0;

        if (_root != 0) {
            previous = table(_root)[slot];

            table(_root)[slot] = static_cast<u32>(entry);
        }

        // Every child that still inherits this slot sees the new entry.  A
        // child with a private table there (a user mapping cloned it) keeps
        // its own mapping.
        for (page_map* child = _first_child; child != nullptr;
             child           = child->_next_sibling) {
            if (child->_root == 0)
                continue;

            auto* child_root = table(child->_root);

            if (child_root[slot] == 0 || child_root[slot] == previous)
                child_root[slot] = static_cast<u32>(entry);
        }
    }

    void page_map::unlink_from_parent() {
        if (_parent == nullptr)
            return;

        auto* parent = const_cast<page_map*>(_parent);

        for (page_map** link = &parent->_first_child; *link != nullptr;
             link            = &(*link)->_next_sibling) {
            if (*link == this) {
                *link = _next_sibling;

                break;
            }
        }

        _parent       = nullptr;
        _next_sibling = nullptr;
        _first_child  = nullptr;
    }

    void page_map::migrate_registry(page_map& source) {
        _parent       = source._parent;
        _first_child  = nullptr;
        _next_sibling = nullptr;

        if (_parent != nullptr) {
            auto* parent = const_cast<page_map*>(_parent);

            _next_sibling        = parent->_first_child;
            parent->_first_child = this;
        }

        source._parent       = nullptr;
        source._first_child  = nullptr;
        source._next_sibling = nullptr;
    }

    bool page_map::map_4k(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (_root == 0 || phys > 0xFFFFFFFFull)
            return false;

        if ((virt & mm::page_mask) != 0 || (phys & mm::page_mask) != 0)
            return false;

        const usz slot = static_cast<usz>(virt >> 22) & (entries_per_table - 1);

        core::spinlock_guard guard(table_lock(slot));

        auto* root = table(_root);

        u32 entry = root[slot];

        u32* page_table = nullptr;

        if ((entry & entry_present) == 0) {
            const u64 frame = mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

            if (frame == mm::allocator::invalid_frame)
                return false;

            page_table = table(static_cast<u32>(frame));

            root[slot] =
                (static_cast<u32>(frame) & address_mask) | entry_present | entry_writable;
        }
        else {
            if ((entry & entry_huge) != 0)
                return false; // M1 never installs PSE blocks here.

            page_table = private_page_table(*this, root, slot);
            if (page_table == nullptr)
                return false;

            entry = root[slot];

            // Upgrade the directory's permission so a user page below it can
            // be reached (the PTE still decides).
            if (has_flag(flags, page_flags::user) && (entry & entry_user) == 0)
                root[slot] |= entry_user;
        }

        const usz index = static_cast<usz>(virt >> 12) & (entries_per_table - 1);

        page_table[index] = (static_cast<u32>(phys) & address_mask) | entry_flags(flags);

        invalidate(virt);

        return true;
    }

    bool page_map::map_2m(vaddr_t virt, paddr_t phys, page_flags flags) {
        // No PSE blocks in this map: a 2 MiB request is 512 4 KiB pages, so
        // callers keep their block-sized interface.
        for (usz index = 0; index < 512; ++index) {
            if (!map_4k(virt + index * mm::page_size, phys + index * mm::page_size,
                        flags))
                return false;
        }

        return true;
    }

    bool page_map::unmap(vaddr_t virt) {
        if (_root == 0)
            return false;

        const usz slot = static_cast<usz>(virt >> 22) & (entries_per_table - 1);

        core::spinlock_guard guard(table_lock(slot));

        auto* root = table(_root);

        u32 entry = root[slot];

        if ((entry & entry_present) == 0 || (entry & entry_huge) != 0)
            return false;

        auto* page_table = private_page_table(*this, root, slot);
        if (page_table == nullptr)
            return false;

        const u32 private_entry = root[slot];
        const usz index         = static_cast<usz>(virt >> 12) & (entries_per_table - 1);

        if ((page_table[index] & entry_present) == 0)
            return false;

        page_table[index] = 0;

        invalidate(virt);

        if (table_empty(page_table)) {
            root[slot] = 0;

            mm::kernel_frames().release(private_entry & address_mask);
        }

        return true;
    }

    bool page_map::protect_4k(vaddr_t virt, page_flags flags) {
        if (_root == 0)
            return false;

        const usz slot = static_cast<usz>(virt >> 22) & (entries_per_table - 1);

        core::spinlock_guard guard(table_lock(slot));

        auto* root = table(_root);

        u32 entry = root[slot];

        if ((entry & entry_present) == 0 || (entry & entry_huge) != 0)
            return false;

        auto* page_table = private_page_table(*this, root, slot);
        if (page_table == nullptr)
            return false;

        const usz index = static_cast<usz>(virt >> 12) & (entries_per_table - 1);
        const u32 old   = page_table[index];

        if ((old & entry_present) == 0)
            return false;

        page_table[index] = (old & address_mask) | entry_flags(flags);

        invalidate(virt);

        return true;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        for (const page_map* map = this; map != nullptr; map = map->_parent) {
            if (map->_root == 0)
                continue;

            const u32 entry =
                table(map->_root)[static_cast<usz>(virt >> 22) & (entries_per_table - 1)];

            if ((entry & entry_present) == 0)
                continue;

            if ((entry & entry_huge) != 0)
                return (static_cast<u64>(entry & 0xFFC00000u)) | (virt & 0x3FFFFF);

            const u32 leaf = table(
                entry &
                address_mask)[static_cast<usz>(virt >> 12) & (entries_per_table - 1)];

            if ((leaf & entry_present) == 0)
                continue;

            return (static_cast<u64>(leaf & address_mask)) | (virt & mm::page_mask);
        }

        return invalid;
    }

    bool page_map::writable(vaddr_t virt) const {
        for (const page_map* map = this; map != nullptr; map = map->_parent) {
            if (map->_root == 0)
                continue;

            const u32 entry =
                table(map->_root)[static_cast<usz>(virt >> 22) & (entries_per_table - 1)];

            if ((entry & entry_present) == 0)
                continue;

            if ((entry & entry_huge) != 0)
                return (entry & entry_writable) != 0;

            const u32 leaf = table(
                entry &
                address_mask)[static_cast<usz>(virt >> 12) & (entries_per_table - 1)];

            if ((leaf & entry_present) == 0)
                continue;

            return (leaf & entry_writable) != 0;
        }

        return false;
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        for (const page_map* map = this; map != nullptr; map = map->_parent) {
            if (map->_root == 0)
                continue;

            const u32 entry =
                table(map->_root)[static_cast<usz>(virt >> 22) & (entries_per_table - 1)];

            if ((entry & entry_present) == 0)
                continue;

            if ((entry & entry_user) == 0)
                return false;

            if ((entry & entry_huge) != 0)
                return true;

            const u32 leaf = table(
                entry &
                address_mask)[static_cast<usz>(virt >> 12) & (entries_per_table - 1)];

            if ((leaf & entry_present) == 0)
                continue;

            return (leaf & entry_user) != 0;
        }

        return false;
    }

    bool page_map::executable(vaddr_t virt) const {
        // No NX on non-PAE 32-bit paging: every mapped page is executable.
        return translate(virt) != invalid;
    }

    void page_map::activate() const {
        if (_root == 0)
            return;

        asm volatile("movl %0, %%cr3" : : "r"(_root) : "memory");

        installed_kernel_map = const_cast<page_map*>(this);
    }

    void page_map::invalidate(vaddr_t virt) {
        asm volatile("invlpg (%0)" : : "r"(static_cast<usz>(virt)) : "memory");
    }
} // namespace astia::arch
