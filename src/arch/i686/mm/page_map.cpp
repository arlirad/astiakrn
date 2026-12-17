#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/mm/frame/allocator.hpp>

#ifdef ASTIA_HOST_TEST
#include <cstdio>
#endif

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
#ifdef ASTIA_HOST_TEST
    /// Host-test observable: how many children the last page_map destructor
    /// reparented.
    int astia_host_reparented_children = 0;
    int astia_host_registrations       = 0;
#endif

    namespace {
        constexpr u32 entry_present       = 1u << 0;
        constexpr u32 entry_writable      = 1u << 1;
        constexpr u32 entry_user          = 1u << 2;
        constexpr u32 entry_write_through = 1u << 3;
        constexpr u32 entry_cache_disable = 1u << 4;
        constexpr u32 entry_huge          = 1u << 7;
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

        // ---- table ownership ------------------------------------------
        //
        // Which page tables a map owns is tracked explicitly instead of
        // being inferred from page-directory entry equality: the MMU sets
        // Accessed/Dirty bits on whichever root it walked, so equal tables
        // can look different (a shared table was once freed as private), and
        // a parent can change its entry after a child was created.  A slot a
        // map does not own points at its parent's table and is never
        // modified or released by it.
        //
        // The shared page_map declaration has no room for a per-map bitmap,
        // so the records live here, keyed by the root frame (stable across
        // page_map moves).

        constexpr usz ownership_words       = entries_per_table / 32; // one bit per slot
        constexpr usz max_ownership_records = 64;

        struct ownership_record {
            u32 root        = 0; // 0 = free record
            u32 parent_root = 0; // root this map was created from (0 = root map)
            u32 words[ownership_words]{};
        };

        ownership_record ownership_records[max_ownership_records];
        core::spinlock   ownership_lock;

        /// An ownership record cannot be claimed or found.  Continuing
        /// without one would make the map invisible to inherited_by_child()
        /// and reparent_children(), so a table still walked by a child could
        /// be handed back to the frame allocator: this is unrecoverable.
        /// Trap like the other i686 bring-up failures (support.cpp); the host
        /// test additionally prints the reason.
        [[noreturn]] void ownership_failure(const char* message) {
#ifdef ASTIA_HOST_TEST
            std::fprintf(stderr, "i686 page_map: %s\n", message);
#else
            (void) message;
#endif
            __builtin_trap();
        }

        ownership_record* find_record_locked(u32 root) {
            for (auto& record : ownership_records) {
                if (record.root == root && root != 0)
                    return &record;
            }

            return nullptr;
        }

        bool slot_owned(u32 root, usz slot) {
            core::spinlock_guard    guard(ownership_lock);
            const ownership_record* record = find_record_locked(root);

            return record != nullptr &&
                   (record->words[slot / 32] & (1u << (slot % 32))) != 0;
        }

        /// True when some map created from `root` still inherits `slot`.
        bool inherited_by_child(u32 root, usz slot) {
            core::spinlock_guard guard(ownership_lock);

            for (const auto& record : ownership_records) {
                if (record.root == 0 || record.parent_root != root)
                    continue;

                if ((record.words[slot / 32] & (1u << (slot % 32))) == 0)
                    return true;
            }

            return false;
        }

        /// Reparent every map created from `root` to `new_parent` (0 makes
        /// them root maps) and report how many there were.
        int reparent_children(u32 root, u32 new_parent) {
            core::spinlock_guard guard(ownership_lock);

            int count = 0;

            for (auto& record : ownership_records) {
                if (record.root == 0 || record.parent_root != root)
                    continue;

                record.parent_root = new_parent;

                ++count;
            }

            return count;
        }

        void mark_owned(u32 root, usz slot) {
            core::spinlock_guard guard(ownership_lock);
            ownership_record*    record = find_record_locked(root);

            if (record == nullptr) {
                for (auto& candidate : ownership_records) {
                    if (candidate.root == 0) {
                        candidate.root = root;
                        record         = &candidate;

                        break;
                    }
                }
            }

            if (record == nullptr)
                ownership_failure("ownership record table exhausted");

            record->words[slot / 32] |= 1u << (slot % 32);
        }

        void drop_record(u32 root) {
            core::spinlock_guard guard(ownership_lock);

            for (auto& record : ownership_records) {
                if (record.root == root) {
                    record.root = 0;

                    for (auto& word : record.words) {
                        word = 0;
                    }

                    return;
                }
            }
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

            if (slot_owned(static_cast<u32>(map.root()), slot))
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

            mark_owned(static_cast<u32>(map.root()), slot);

            return fresh;
        }

        /// The kernel's installed address space, returned by
        /// kernel_page_map().
        page_map* installed_kernel_map = nullptr;

        /// Serialises the shared kernel-half slots across address spaces.
        core::spinlock kernel_slot_lock;

#ifdef ASTIA_HOST_TEST
        /// Host-test model of CR3: user mode cannot touch the real register,
        /// so activate() records the root here and the destructor compares
        /// against it exactly as the kernel does.
        u32 host_active_root = 0;
#endif

        /// This CPU's CR3, as a physical root.
        u32 active_root() {
#ifdef ASTIA_HOST_TEST
            return host_active_root;
#else
            u32 value = 0;

            asm volatile("movl %%cr3, %0" : "=r"(value));

            return value & address_mask;
#endif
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
        const u32 root_frame = static_cast<u32>(_root);
        if (root_frame == 0)
            return;

        // Children keep inheriting this map's tables.  Reparent them in the
        // ownership registry (their _parent chain must stay valid too) and do
        // not release the tables below - leaking them is safer than handing
        // live page tables to the frame allocator.  The registry is the only
        // source for that lifetime decision; _first_child is just the
        // publication list and must be spliced to agree with it.
        auto* new_parent = const_cast<page_map*>(_parent);

        const int children = reparent_children(
            root_frame, new_parent != nullptr ? static_cast<u32>(new_parent->root()) : 0);
        const bool has_children = children != 0;

#ifdef ASTIA_HOST_TEST
        astia_host_reparented_children = children;
#endif

        while (_first_child != nullptr) {
            page_map* child = _first_child;

            _first_child = child->_next_sibling;

            child->_parent = new_parent;
            child->_next_sibling =
                new_parent != nullptr ? new_parent->_first_child : nullptr;

            if (new_parent != nullptr)
                new_parent->_first_child = child;
        }

        // Always leave the parent's child list, even when the map is still
        // loaded: a dangling registry entry would outlive the object.
        unlink_from_parent();

        if (root_frame == active_root()) {
            // Destroying the installed map is a caller bug: its tables are in
            // use by the CPU right now and cannot be returned.  The kernel
            // keeps the documented safe behavior (drop the ownership record
            // and leak the tree); the host test traps so the bug is not
            // hidden there.
#ifdef ASTIA_HOST_TEST
            ownership_failure("destroying the installed root");
#else
            drop_record(root_frame);

            _root = 0;

            return;
#endif
        }

        auto* root = table(root_frame);

        for (usz slot = 0; !has_children && slot < entries_per_table; ++slot) {
            const u32 entry = root[slot];

            if ((entry & entry_present) == 0 || (entry & entry_huge) != 0)
                continue;

            // Only tables this map created are its to release; inherited
            // entries belong to an ancestor.
            if (!slot_owned(root_frame, slot))
                continue;

            mm::kernel_frames().release(entry & address_mask);
        }

        drop_record(root_frame);

        mm::kernel_frames().release(root_frame);

        _root = 0;
    }

    page_map page_map::create(const page_map* parent) {
        const u64 frame = mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

        if (frame == mm::allocator::invalid_frame)
            return page_map{};

        page_map result{frame, parent};

        // Nothing is owned yet: every slot is inherited from the parent
        // until a write clones it.
        {
            core::spinlock_guard record_guard(ownership_lock);

            ownership_record* record = find_record_locked(static_cast<u32>(frame));

            if (record == nullptr) {
                for (auto& candidate : ownership_records) {
                    if (candidate.root == 0) {
                        candidate.root = static_cast<u32>(frame);
                        record         = &candidate;

                        break;
                    }
                }
            }

            if (record == nullptr)
                ownership_failure("ownership record table exhausted");

            record->parent_root =
                parent != nullptr ? static_cast<u32>(parent->root()) : 0;

            for (auto& word : record->words) {
                word = 0;
            }
        }

        // Register in the parent's child list here: with copy elision the
        // returned object IS `result`, and without it the move constructor
        // re-points the entry (migrate_registry).  Either way every live child
        // is reachable from its parent.
        if (parent != nullptr) {
            auto* parent_map = const_cast<page_map*>(parent);

            result._next_sibling     = parent_map->_first_child;
            parent_map->_first_child = &result;

#ifdef ASTIA_HOST_TEST
            ++astia_host_registrations;
#endif
        }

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
            // The destructor reparents children against this map's real
            // parent, so do not unlink first (that would null the parent
            // before the reparenting pass).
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

        // Every child that still inherits this slot sees the new entry, and
        // its own inheriting descendants do too.  A child with a private
        // table there (a user mapping cloned it) keeps its own mapping and
        // stops the walk - its subtree inherits from it, not from us.
        for (page_map* child = _first_child; child != nullptr;
             child           = child->_next_sibling) {
            if (child->_root == 0)
                continue;

            auto* child_root = table(child->_root);

            if (child_root[slot] == 0 || child_root[slot] == previous)
                child->publish_kernel_entry_locked(slot, entry);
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

            // The PDE's U/S bit gates the whole 4 MiB region: a fresh table
            // for a user mapping must be user-reachable from the start, not
            // only after a later mapping in the same slot upgrades it.
            root[slot] = (static_cast<u32>(frame) & address_mask) | entry_present |
                         entry_writable |
                         (has_flag(flags, page_flags::user) ? entry_user : 0);

            mark_owned(static_cast<u32>(_root), slot);

            // A kernel slot that did not exist when a child was created must
            // reach that child's own root too (the hardware walk does not
            // consult the parent): publish under the kernel-slot lock the
            // guard above already holds.
            if (is_kernel_slot(slot))
                publish_kernel_entry_locked(slot, root[slot]);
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
            // A child that inherited this slot still walks the table through
            // its own root entry: keep the frame (and the parent entry) alive
            // until no child references it.  The table is then released by
            // whoever unmaps it last, or leaks with the parent - safer than
            // handing live page tables back to the frame allocator.
            if (!inherited_by_child(static_cast<u32>(_root), slot)) {
                root[slot] = 0;

                mm::kernel_frames().release(private_entry & address_mask);
            }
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

        // A user PTE under a supervisor PDE still faults (the CPU checks
        // U/S at both levels): upgrade the top-level entry exactly like
        // map_4k does when it adds a page to an existing table.
        if (has_flag(flags, page_flags::user) && (root[slot] & entry_user) == 0)
            root[slot] |= entry_user;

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

            // Hardware requires write permission at both levels.
            if ((entry & entry_writable) == 0)
                return false;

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

#ifdef ASTIA_HOST_TEST
        host_active_root = static_cast<u32>(_root);
#else
        asm volatile("movl %0, %%cr3" : : "r"(_root) : "memory");
#endif

        installed_kernel_map = const_cast<page_map*>(this);
    }

    void page_map::invalidate(vaddr_t virt) {
#ifndef ASTIA_HOST_TEST
        asm volatile("invlpg (%0)" : : "r"(static_cast<usz>(virt)) : "memory");
#else
        (void) virt;
#endif
    }
} // namespace astia::arch
