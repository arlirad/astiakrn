#include <astia/arch/page_map.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "cache.hpp"
#include "memory_policy.hpp"

// ARMv7-A short-descriptor implementation of the shared page_map API.
//
// Translation uses two levels: a 16 KiB level-1 table (4096 descriptors)
// holding either 1 MiB sections or pointers to 1 KiB level-2 coarse tables
// (256 descriptors) of 4 KiB small pages.  Table frames come from a bounded
// static arena until the generic frame allocator exists, then from it.
//
// The kernel identity window starts at user_layout_policy::kernel_window_base
// (0x0800_0000 on virt): create(parent) copies those entries so a child
// address space sees the kernel's device sections, the RAM identity map and
// the heap.  Slots below the window belong to user space and are never
// inherited.  recursive_base is 0 - ARMv7 does not install a recursive slot.

namespace astia::arch {
    namespace {
        constexpr usz level1_entries = 4096;
        constexpr usz level2_entries = 256;

        constexpr u32 page_size    = 4096;
        constexpr u32 section_size = 0x100000;

        constexpr u32 level1_table_bytes = level1_entries * 4;
        constexpr u32 level2_table_bytes = level2_entries * 4;

        constexpr usz kernel_first_slot =
            static_cast<usz>(user_layout_policy::kernel_window_base >> 20);

        // Level-1 descriptor types.
        constexpr u32 l1_type_mask = 0x3;
        constexpr u32 l1_coarse    = 0x1;
        constexpr u32 l1_section   = 0x2;

        // Level-2 descriptor types.
        constexpr u32 l2_small = 0x2;

        constexpr u32 page_address_mask    = 0xfffff000u;
        constexpr u32 section_address_mask = 0xfff00000u;
        constexpr u32 coarse_address_mask  = 0xfffffc00u;

        constexpr u32 b_bit             = 1u << 2;
        constexpr u32 c_bit             = 1u << 3;
        constexpr u32 xn_bit            = 1u << 4; // section
        constexpr u32 s_bit             = 1u << 16;
        constexpr u32 section_ap_shift  = 10;
        constexpr u32 section_tex_shift = 12;
        constexpr u32 section_ap2_bit   = 1u << 15;

        constexpr u32 page_ap_shift  = 4;
        constexpr u32 page_tex_shift = 6;
        constexpr u32 page_ap2_bit   = 1u << 9;
        constexpr u32 page_s_bit     = 1u << 10;
        constexpr u32 page_xn_bit    = 1u << 0;

        constexpr usz root_capacity  = 4;
        constexpr usz table_capacity = 32;

        struct table_arena {
            alignas(level1_table_bytes) u32 roots[root_capacity][level1_entries]{};
            alignas(level2_table_bytes) u32 tables[table_capacity][level2_entries]{};
            bool root_used[root_capacity]{};
            usz  free_tables[table_capacity]{};
            usz  free_count = 0;
            usz  used       = 0;
        };

        table_arena arena;

        u32* alloc_root() {
#if !defined(ASTIA_HOST_TEST) && defined(ASTIA_ARMV7_GENERIC)
            if (mm::kernel_frames().initialized()) {
                // TTBR0 must be aligned to the 16 KiB level-1 table when
                // TTBCR.N is 0; a buddy block of four frames is.
                const paddr_t frame = mm::kernel_frames().alloc(
                    level1_table_bytes / page_size, mm::frame_flags::zeroed);

                return frame == mm::allocator::invalid_frame
                           ? nullptr
                           : reinterpret_cast<u32*>(static_cast<usz>(frame));
            }
#endif
            for (usz index = 0; index < root_capacity; ++index) {
                if (!arena.root_used[index]) {
                    arena.root_used[index] = true;

                    return arena.roots[index];
                }
            }

            return nullptr;
        }

        void release_root(u32* table) {
            for (usz index = 0; index < root_capacity; ++index) {
                if (arena.roots[index] == table) {
                    arena.root_used[index] = false;

                    return;
                }
            }

#if !defined(ASTIA_HOST_TEST) && defined(ASTIA_ARMV7_GENERIC)
            if (mm::kernel_frames().initialized())
                mm::kernel_frames().release(
                    static_cast<u64>(reinterpret_cast<usz>(table)),
                    level1_table_bytes / page_size);
#endif
        }

        u32* alloc_level2() {
#if !defined(ASTIA_HOST_TEST) && defined(ASTIA_ARMV7_GENERIC)
            if (mm::kernel_frames().initialized()) {
                const paddr_t frame =
                    mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

                return frame == mm::allocator::invalid_frame
                           ? nullptr
                           : reinterpret_cast<u32*>(static_cast<usz>(frame));
            }
#endif
            usz index = 0;

            if (arena.free_count != 0)
                index = arena.free_tables[--arena.free_count];
            else if (arena.used < table_capacity)
                index = arena.used++;
            else
                return nullptr;

            for (usz entry = 0; entry < level2_entries; ++entry) {
                arena.tables[index][entry] = 0;
            }

            return arena.tables[index];
        }

        void release_level2(u32* table) {
            for (usz index = 0; index < table_capacity; ++index) {
                if (arena.tables[index] == table) {
                    if (arena.free_count < table_capacity)
                        arena.free_tables[arena.free_count++] = index;

                    return;
                }
            }

#if !defined(ASTIA_HOST_TEST) && defined(ASTIA_ARMV7_GENERIC)
            // alloc_level2 hands out frames once the frame allocator is up;
            // return them the same way instead of leaking every table.
            if (mm::kernel_frames().initialized())
                mm::kernel_frames().release(
                    static_cast<u64>(reinterpret_cast<usz>(table)), 1);
#endif
        }

        constexpr usz level1_index(vaddr_t virt) {
            return static_cast<usz>(virt >> 20);
        }

        constexpr usz level2_index(vaddr_t virt) {
            return static_cast<usz>((virt >> 12) & 0xff);
        }

        constexpr bool is_fault(u32 entry) {
            return (entry & l1_type_mask) == 0;
        }

        constexpr bool is_l1_table(u32 entry) {
            return (entry & l1_type_mask) == l1_coarse;
        }

        constexpr bool is_section(u32 entry) {
            return (entry & l1_type_mask) == l1_section;
        }

        /// Publish one translation-table descriptor.  The MMU walker reads the
        /// tables from the point of coherency and does not snoop a dirty
        /// data-cache line, so the write must be cleaned before the TLB is
        /// invalidated.  Callers still invalidate the TLB afterwards.
        void commit_entry(u32& entry, u32 value) {
            entry = value;

            armv7::cache::clean_data(reinterpret_cast<u64>(&entry), sizeof entry);
        }

        struct memory_attributes {
            u32 tex;
            u32 c;
            u32 b;
        };

        constexpr memory_attributes memory_type(page_flags flags) {
            if (has_flag(flags, page_flags::device))
                return {0, 0, 1}; // shareable device

            if (has_flag(flags, page_flags::write_combining))
                return {1, 0, 0}; // normal, non-cacheable

            if (has_flag(flags, page_flags::cache_disable) ||
                has_flag(flags, page_flags::write_through))
                return {0, 0, 0}; // strongly ordered

            return {1, 1, 1}; // write-back write-allocate
        }

        /// AP[1:0] for the given flags (the AP[2] read-only bit is separate).
        constexpr u32 ap_low(page_flags flags) {
            const bool user  = has_flag(flags, page_flags::user);
            const bool write = has_flag(flags, page_flags::writable);

            // VMSAv7: 000 is no access, 001 privileged RW, 010 privileged RW
            // + user RO, 011 full RW.  AP[2] (set by ap2()) makes a page
            // read-only for the privileged side.
            if (user)
                return write ? 0x3 : 0x2;

            return 0x1;
        }

        constexpr bool ap2(page_flags flags) {
            return !has_flag(flags, page_flags::writable);
        }

        constexpr u32 section_attributes(page_flags flags) {
            const memory_attributes memory = memory_type(flags);

            u32 descriptor = l1_section | (armv7::shareable_normal_memory ? s_bit : 0);

            descriptor |= memory.b ? b_bit : 0;
            descriptor |= memory.c ? c_bit : 0;
            descriptor |= memory.tex << section_tex_shift;
            descriptor |= ap_low(flags) << section_ap_shift;
            descriptor |= ap2(flags) ? section_ap2_bit : 0;

            if (has_flag(flags, page_flags::no_execute) ||
                has_flag(flags, page_flags::device))
                descriptor |= xn_bit;

            return descriptor;
        }

        constexpr u32 page_attributes(page_flags flags) {
            const memory_attributes memory = memory_type(flags);

            // Normal pages are Shareable only on a multiprocessor port (see
            // memory_policy.hpp); device pages match the device sections,
            // which stay Shareable.
            const bool shareable =
                armv7::shareable_normal_memory || has_flag(flags, page_flags::device);

            u32 descriptor = l2_small | (shareable ? page_s_bit : 0);

            descriptor |= memory.b ? b_bit : 0;
            descriptor |= memory.c ? c_bit : 0;
            descriptor |= memory.tex << page_tex_shift;
            descriptor |= ap_low(flags) << page_ap_shift;
            descriptor |= ap2(flags) ? page_ap2_bit : 0;

            if (has_flag(flags, page_flags::no_execute) ||
                has_flag(flags, page_flags::device))
                descriptor |= page_xn_bit;

            return descriptor;
        }

        /// Re-encode a section's attribute bits for every small page of it.
        constexpr u32 section_to_page_attributes(u32 section) {
            u32 descriptor = l2_small;

            descriptor |= section & b_bit;
            descriptor |= section & c_bit;
            descriptor |= ((section >> section_tex_shift) & 0x7) << page_tex_shift;
            descriptor |= ((section >> section_ap_shift) & 0x3) << page_ap_shift;
            descriptor |= (section & section_ap2_bit) != 0 ? page_ap2_bit : 0;
            descriptor |= (section & s_bit) != 0 ? page_s_bit : 0;
            descriptor |= (section & xn_bit) != 0 ? page_xn_bit : 0;

            return descriptor;
        }

        bool table_empty(const u32* table, usz entries) {
            for (usz index = 0; index < entries; ++index) {
                if (!is_fault(table[index]))
                    return false;
            }

            return true;
        }

        /// Return every level-2 table a root owns to the allocator.
        ///
        /// create() copies the parent's kernel window entries into the child
        /// root, so those tables are shared with the parent (and with every
        /// other child).  Only a root without a parent, or the slots below
        /// the window that create() never copies, belong to this root.
        void release_root_tree(u32* root, bool shares_kernel_window) {
            const usz limit = shares_kernel_window ? kernel_first_slot : level1_entries;

            for (usz index = 0; index < limit; ++index) {
                const u32 entry = root[index];

                if (is_l1_table(entry))
                    release_level2(reinterpret_cast<u32*>(
                        static_cast<usz>(entry & coarse_address_mask)));
            }
        }

        void release_map(u32* root, bool shares_kernel_window) {
            release_root_tree(root, shares_kernel_window);
            release_root(root);
        }

        enum class leaf_level {
            none,
            section,
            page,
        };

        /// Walk one map's own tables.  `root_absent` distinguishes "this map
        /// has nothing in this level-1 slot" (the only case where the parent
        /// fallback applies) from a hole deeper in the walk.
        bool find_leaf(const page_map& map, vaddr_t virt, u32& leaf, leaf_level& level,
                       bool& root_absent) {
            root_absent = false;
            level       = leaf_level::none;

            if (!map.valid() || virt > 0xffffffffull)
                return false;

            const auto* root = reinterpret_cast<const u32*>(static_cast<usz>(map.root()));

            const u32 entry = root[level1_index(virt)];

            if (is_fault(entry)) {
                root_absent = true;

                return false;
            }

            if (is_section(entry)) {
                leaf  = entry;
                level = leaf_level::section;

                return true;
            }

            if (!is_l1_table(entry))
                return false;

            const auto* table = reinterpret_cast<const u32*>(
                static_cast<usz>(entry & coarse_address_mask));

            const u32 page = table[level2_index(virt)];

            if (is_fault(page))
                return false;

            leaf  = page;
            level = leaf_level::page;

            return true;
        }

        constexpr vaddr_t leaf_base(u32 leaf, leaf_level level) {
            if (level == leaf_level::section)
                return leaf & section_address_mask;

            return leaf & page_address_mask;
        }

        constexpr vaddr_t leaf_offset(vaddr_t virt, leaf_level level) {
            return level == leaf_level::section ? virt & (section_size - 1)
                                                : virt & (page_size - 1);
        }

        u32* ensure_level2(u32& entry) {
            if (!is_fault(entry)) {
                if (!is_l1_table(entry))
                    return nullptr;

                return reinterpret_cast<u32*>(
                    static_cast<usz>(entry & coarse_address_mask));
            }

            u32* table = alloc_level2();
            if (table == nullptr)
                return nullptr;

            // The table was zeroed by the CPU, so its lines are dirty: clean
            // them before publishing the L1 descriptor.  A walker translating
            // in this 1 MiB region in between could otherwise read recycled
            // DRAM (possibly another process's descriptors) instead of a
            // fault.  This path also runs on an already-active map - the
            // kernel heap creates its tables after activation.
            armv7::cache::clean_data(reinterpret_cast<u64>(table),
                                     level2_entries * sizeof(u32));

            commit_entry(entry, (static_cast<u32>(reinterpret_cast<usz>(table)) &
                                 coarse_address_mask) |
                                    l1_coarse);

            return table;
        }

        /// Replace a section with a level-2 table of small pages inheriting
        /// its attributes.
        bool split_section(u32& section) {
            const u32 base       = section & section_address_mask;
            const u32 attributes = section_to_page_attributes(section);

            u32* table = alloc_level2();
            if (table == nullptr)
                return false;

            for (usz index = 0; index < level2_entries; ++index) {
                table[index] = (base + static_cast<u32>(index * page_size)) | attributes;
            }

            // The whole table was just written: clean it in one pass, then
            // publish the L1 descriptor that makes the walker use it.
            armv7::cache::clean_data(reinterpret_cast<u64>(table),
                                     level2_entries * sizeof(u32));

            commit_entry(section, (static_cast<u32>(reinterpret_cast<usz>(table)) &
                                   coarse_address_mask) |
                                      l1_coarse);

            return true;
        }

        page_map kernel_map_storage;

        void dsb_isb() {
            __asm__ volatile("dsb\n\tisb" : : : "memory");
        }
    } // namespace

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent) {
        other._root   = 0;
        other._parent = nullptr;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this != &other) {
            if (valid())
                release_map(reinterpret_cast<u32*>(static_cast<usz>(_root)),
                            _parent != nullptr);

            _root         = other._root;
            _parent       = other._parent;
            other._root   = 0;
            other._parent = nullptr;
        }

        return *this;
    }

    page_map::~page_map() {
        if (valid())
            release_map(reinterpret_cast<u32*>(static_cast<usz>(_root)),
                        _parent != nullptr);
    }

    page_map page_map::create(const page_map* parent) {
        u32* root = alloc_root();
        if (root == nullptr)
            return page_map{};

        page_map map{static_cast<paddr_t>(reinterpret_cast<usz>(root)), parent};

        if (parent != nullptr && parent->valid()) {
            const auto* source =
                reinterpret_cast<const u32*>(static_cast<usz>(parent->root()));

            // Share the kernel identity window and everything above it.  A
            // process executes kernel code with its own root installed, so
            // the device sections must be present in the hardware walk, not
            // only through the software parent fallback.  Slots below the
            // window are user space and are never inherited.
            for (usz slot = kernel_first_slot; slot < level1_entries; ++slot) {
                root[slot] = source[slot];
            }
        }

        return map;
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz count, page_flags flags) {
        return detail::map_pages(*this, virt, phys, count, flags);
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (!valid() || (virt & (page_size - 1)) != 0 || (phys & (page_size - 1)) != 0 ||
            virt > 0xffffffffull || phys > 0xffffffffull)
            return false;

        auto* root = reinterpret_cast<u32*>(static_cast<usz>(_root));

        u32& entry = root[level1_index(virt)];

        if (is_section(entry) && !split_section(entry))
            return false;

        u32* table = ensure_level2(entry);
        if (table == nullptr)
            return false;

        commit_entry(table[level2_index(virt)],
                     (static_cast<u32>(phys) & page_address_mask) |
                         page_attributes(flags));

        invalidate(virt);

        return true;
    }

    bool page_map::map_large_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (!valid() || (virt & (0x200000 - 1)) != 0 || (phys & (0x200000 - 1)) != 0)
            return false;

        auto* root = reinterpret_cast<u32*>(static_cast<usz>(_root));

        // No 2 MiB descriptor exists in the short-descriptor format: map two
        // 1 MiB sections, and fail if a finer table already covers either.
        for (u32 half = 0; half < 2; ++half) {
            const vaddr_t address = virt + static_cast<vaddr_t>(half) * section_size;

            u32& entry = root[level1_index(address)];

            if (is_l1_table(entry))
                return false;

            commit_entry(entry, (static_cast<u32>(phys + half * section_size) &
                                 section_address_mask) |
                                    section_attributes(flags));
        }

        invalidate(virt);

        return true;
    }

    bool page_map::unmap(vaddr_t virt) {
        if (!valid() || virt > 0xffffffffull)
            return false;

        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return false;

        auto* root = reinterpret_cast<u32*>(static_cast<usz>(_root));

        const usz index1 = level1_index(virt);

        if (level == leaf_level::section) {
            if (leaf_offset(virt, level) != 0)
                return false;

            commit_entry(root[index1], 0);

            invalidate(virt);

            return true;
        }

        auto* table =
            reinterpret_cast<u32*>(static_cast<usz>(root[index1] & coarse_address_mask));

        const usz index2 = level2_index(virt);

        commit_entry(table[index2], 0);

        const bool release = table_empty(table, level2_entries);
        if (release)
            commit_entry(root[index1], 0);

        invalidate(virt);

        if (release)
            release_level2(table);

        return true;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        if (!valid() || (virt & (page_size - 1)) != 0)
            return false;

        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent) ||
            level != leaf_level::page)
            return false;

        auto* root = reinterpret_cast<u32*>(static_cast<usz>(_root));

        auto* table = reinterpret_cast<u32*>(
            static_cast<usz>(root[level1_index(virt)] & coarse_address_mask));

        commit_entry(table[level2_index(virt)],
                     (leaf & page_address_mask) | page_attributes(flags));

        invalidate(virt);

        return true;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent)) {
            if (root_absent && _parent != nullptr)
                return _parent->translate(virt);

            return invalid;
        }

        return leaf_base(leaf, level) + leaf_offset(virt, level);
    }

    bool page_map::writable(vaddr_t virt) const {
        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return root_absent && _parent != nullptr && _parent->writable(virt);

        const u32 ap2_bit = level == leaf_level::section ? section_ap2_bit : page_ap2_bit;

        return (leaf & ap2_bit) == 0;
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return root_absent && _parent != nullptr && _parent->user_accessible(virt);

        const u32 shift = level == leaf_level::section ? section_ap_shift : page_ap_shift;

        // User access exists only when AP[1] is set; AP[2] only narrows the
        // privileged side to read-only.
        return ((leaf >> shift) & 0x2) != 0;
    }

    bool page_map::executable(vaddr_t virt) const {
        u32 leaf = 0;

        leaf_level level = leaf_level::none;

        bool root_absent = false;

        if (!find_leaf(*this, virt, leaf, level, root_absent))
            return root_absent && _parent != nullptr && _parent->executable(virt);

        const u32 xn = level == leaf_level::section ? xn_bit : page_xn_bit;

        return (leaf & xn) == 0;
    }

    void page_map::activate() const {
        if (!valid())
            return;

        // The translation walker reads the tables from memory, while the CPU
        // wrote them through the data cache: clean the root table and every
        // second-level table it points at to the point of coherency first.
        // Without this the walker can read stale entries and abort as soon as
        // the new map is installed (QEMU has no cache and never shows it).
        // This is a bulk fallback for installing a map, not a substitute for
        // cleaning each descriptor update on a map that is already active.
        const u32 table = static_cast<u32>(_root);

        astia::arch::armv7::cache::clean_data(table, 4096 * sizeof(u32));

        const auto* root = reinterpret_cast<const u32*>(table);

        for (u32 slot = 0; slot < 4096; ++slot) {
            if ((root[slot] & 0x3u) == 0x1u)
                astia::arch::armv7::cache::clean_data(root[slot] & ~0x3ffu,
                                                      256 * sizeof(u32));
        }

        __asm__ volatile("dsb" : : : "memory");
        __asm__ volatile("mcr p15, 0, %0, c2, c0, 0" : : "r"(table) : "memory");
        __asm__ volatile("mcr p15, 0, %0, c8, c7, 0" : : "r"(0) : "memory");

        dsb_isb();
    }

    void page_map::invalidate(vaddr_t virt) {
        if (virt > 0xffffffffull)
            return;

        __asm__ volatile("dsb" : : : "memory");
        __asm__ volatile("mcr p15, 0, %0, c8, c7, 1"
                         :
                         : "r"(static_cast<u32>(virt))
                         : "memory");
        __asm__ volatile("dsb\n\tisb" : : : "memory");
    }

    page_map* kernel_page_map() {
        return &kernel_map_storage;
    }
} // namespace astia::arch
