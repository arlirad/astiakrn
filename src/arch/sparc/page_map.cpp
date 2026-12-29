#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "cpu.hpp"
#include "mmu.hpp"
#include "srmmu_access.hpp"

// SPARC V8 Reference MMU implementation of the shared page_map API.
//
// The SRMMU walks a per-context table, then three page-table levels:
// VA[31:24] -> L0 (256 entries), VA[23:18] -> L1 (64), VA[17:12] -> L2 (64
// PTEs), terminating in 4 KiB PTEs (SPARC V8 manual, chapter 6).  Address
// spaces are SRMMU *contexts*: the context table is global and the context
// register selects the active address space, so a switch is a context write,
// not a root-table write.
//
// The early-boot identity map (src/arch/sparc/mmu.cpp) owns the live tables.
// The kernel page_map adopts that mapping by cloning the live L0 into a fresh
// context, so generic code keeps identity access to RAM and the on-board I/O
// window.  Child maps copy only the entries outside the user VA policy range,
// which keeps user mappings private while kernel mappings stay shared.
namespace astia::arch {
    namespace {
        constexpr u32 page_size = 4096;

        constexpr u32 l0_entries = 256;
        constexpr u32 l1_entries = 64;
        constexpr u32 l2_entries = 64;

        // SRMMU registers live in ASI 0x04 (MMU registers).
        constexpr u32 register_control       = 0x000;
        constexpr u32 register_context       = 0x200;
        constexpr u32 register_fault_status  = 0x300;
        constexpr u32 register_fault_address = 0x400;

        // PTE bits from the SPARC V8 reference MMU layout.
        constexpr u32 pte_type_pointer = 1;
        constexpr u32 pte_type_page    = 2;
        constexpr u32 pte_write        = 1u << 2;
        constexpr u32 pte_execute      = 1u << 3;
        constexpr u32 pte_referenced   = 1u << 5;
        constexpr u32 pte_modified     = 1u << 6;
        constexpr u32 pte_cache        = 1u << 7;

        constexpr u32 pointer_mask = ~3u; // table-descriptor address bits (entry >> 4)
        constexpr u32 page_mask    = 0xffffff00;

        constexpr u32 kernel_context_start = 2;
        constexpr u32 context_capacity     = 256;

        // Early-boot pool: enough tables for the kernel map and the first
        // process address spaces before the frame allocator exists.
        constexpr u32 l0_pool_entries = 8;
        constexpr u32 l1_pool_entries = 64;
        constexpr u32 l2_pool_entries = 256;

        alignas(page_size) u32 l0_pool[l0_pool_entries][l0_entries]{};
        alignas(page_size) u32 l1_pool[l1_pool_entries][l1_entries]{};
        alignas(page_size) u32 l2_pool[l2_pool_entries][l2_entries]{};

        u32 l0_used = 0;
        u32 l1_used = 0;
        u32 l2_used = 0;

        /// Context assigned to each root table.  Keyed by L0 address so a
        /// page_map move keeps its context.
        struct context_slot {
            u32  root    = 0;
            u32  context = 0;
            bool used    = false;
        };

        context_slot contexts[context_capacity]{};

        page_map kernel_map;

        u32 read_register(u32 address) {
            u32 value = 0;

            __asm__ volatile("lda [%1] 0x04, %0" : "=r"(value) : "r"(address) : "memory");

            return value;
        }

        void write_register(u32 address, u32 value) {
            __asm__ volatile("sta %1, [%0] 0x04" : : "r"(address), "r"(value) : "memory");
        }

        /// Flush the whole TLB through ASI 0x03, the sequence the early-boot
        /// stage uses after programming new tables.
        void flush_tlb() {
            constexpr u32 flush_entire = 0x400;
            u32           address      = flush_entire;

            __asm__ volatile("sta %%g0, [%0] 0x03" : : "r"(address) : "memory");
        }

        u32* context_table() {
            return astia::arch::sparc::mmu::kernel_context_table();
        }

        u32 live_level0() {
            return reinterpret_cast<u32>(astia::arch::sparc::mmu::kernel_level0());
        }

        u32 table_pointer(u32 table_address) {
            return (table_address >> 4) | pte_type_pointer;
        }

        void clear_table(u32* table, u32 entries) {
            for (u32 index = 0; index < entries; ++index) {
                table[index] = 0;
            }
        }

        u32* allocate_l0() {
            if (mm::kernel_frames().initialized()) {
                const paddr_t frame =
                    mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

                if (frame != mm::allocator::invalid_frame)
                    return reinterpret_cast<u32*>(static_cast<usz>(frame));

                return nullptr;
            }

            if (l0_used == l0_pool_entries)
                return nullptr;

            u32* table = l0_pool[l0_used++];

            clear_table(table, l0_entries);

            return table;
        }

        u32* allocate_l1() {
            if (mm::kernel_frames().initialized()) {
                const paddr_t frame =
                    mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

                if (frame != mm::allocator::invalid_frame)
                    return reinterpret_cast<u32*>(static_cast<usz>(frame));

                return nullptr;
            }

            if (l1_used == l1_pool_entries)
                return nullptr;

            u32* table = l1_pool[l1_used++];

            clear_table(table, l1_entries);

            return table;
        }

        u32* allocate_l2() {
            if (mm::kernel_frames().initialized()) {
                const paddr_t frame =
                    mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

                if (frame != mm::allocator::invalid_frame)
                    return reinterpret_cast<u32*>(static_cast<usz>(frame));

                return nullptr;
            }

            if (l2_used == l2_pool_entries)
                return nullptr;

            u32* table = l2_pool[l2_used++];

            clear_table(table, l2_entries);

            return table;
        }

        void release_table(u32* table) {
            for (u32 index = 0; index < l0_used; ++index) {
                if (l0_pool[index] == table) {
                    clear_table(table, l0_entries);

                    return;
                }
            }

            for (u32 index = 0; index < l1_used; ++index) {
                if (l1_pool[index] == table) {
                    clear_table(table, l1_entries);

                    return;
                }
            }

            for (u32 index = 0; index < l2_used; ++index) {
                if (l2_pool[index] == table) {
                    clear_table(table, l2_entries);

                    return;
                }
            }

            if (mm::kernel_frames().initialized())
                mm::kernel_frames().release(
                    static_cast<paddr_t>(reinterpret_cast<usz>(table)));
        }

        u32 assign_context(u32 root) {
            for (context_slot& slot : contexts) {
                if (slot.used && slot.root == root)
                    return slot.context;
            }

            for (u32 index = kernel_context_start; index < context_capacity; ++index) {
                if (contexts[index].used)
                    continue;

                contexts[index] = {root, index, true};

                return index;
            }

            return 0;
        }

        u32 context_of_root(u32 root) {
            for (const context_slot& slot : contexts) {
                if (slot.used && slot.root == root)
                    return slot.context;
            }

            return 0;
        }

        u32 page_entry(u32 physical, page_flags flags) {
            // User mappings keep no-read clear; kernel mappings set it, so the
            // SRMMU denies ring 3 while the supervisor keeps the intended
            // read/write/execute permissions.
            const u32 access = sparc::access_for(flags);

            u32 entry = (physical >> 4) | pte_type_page | (access << 2) | pte_referenced |
                        pte_modified;

            const bool device = has_flag(flags, page_flags::device) ||
                                has_flag(flags, page_flags::cache_disable);
            if (!device)
                entry |= pte_cache;

            return entry;
        }

        bool is_leaf(u32 entry) {
            return (entry & 3u) == pte_type_page;
        }

        bool is_pointer(u32 entry) {
            return (entry & 3u) == pte_type_pointer;
        }

        u32 l0_index(vaddr_t virt) {
            return static_cast<u32>((virt >> 24) & 0xffu);
        }

        u32 l1_index(vaddr_t virt) {
            return static_cast<u32>((virt >> 18) & 0x3fu);
        }

        u32 l2_index(vaddr_t virt) {
            return static_cast<u32>((virt >> 12) & 0x3fu);
        }

        /// User VA policy range: L0 entries covering it are never inherited
        /// from the parent, so user mappings always live in private tables.
        bool user_region(vaddr_t virt) {
            return virt >= user_layout_policy::image_base - (16u << 20) &&
                   virt < user_layout_policy::address_limit;
        }

        /// Release the SRMMU context-table entry and the context slot that
        /// belong to a root table, then return the root table itself.  The
        /// lower-level tables are not walked: kernel entries are shared with
        /// the parent map and cannot be freed from here.
        void release_address_space(paddr_t root) {
            if (root == 0)
                return;

            const u32 value = static_cast<u32>(root);

            for (context_slot& slot : contexts) {
                if (!slot.used || slot.root != value)
                    continue;

                if (context_table()[slot.context] == table_pointer(value))
                    context_table()[slot.context] = 0;

                slot = {};

                break;
            }

            release_table(reinterpret_cast<u32*>(static_cast<usz>(root)));
        }
    } // namespace

    page_map* kernel_page_map() {
        return &kernel_map;
    }

    page_map page_map::create(const page_map* parent) {
        u32* root = allocate_l0();
        if (root == nullptr)
            return page_map{};

        if (parent != nullptr && parent->valid()) {
            const u32* parent_root =
                reinterpret_cast<const u32*>(static_cast<usz>(parent->root()));

            for (u32 index = 0; index < l0_entries; ++index) {
                const vaddr_t region = static_cast<vaddr_t>(index) << 24;

                if (!user_region(region))
                    root[index] = parent_root[index];
            }
        }
        else if ((read_register(register_control) & 1u) != 0) {
            // Adopt the live early-boot identity map: every entry of the
            // active context is copied into the new root.
            const u32* live =
                reinterpret_cast<const u32*>(static_cast<usz>(live_level0()));

            for (u32 index = 0; index < l0_entries; ++index) {
                root[index] = live[index];
            }
        }

        const u32 context = assign_context(static_cast<u32>(reinterpret_cast<usz>(root)));
        if (context == 0) {
            release_table(root);

            return page_map{};
        }

        context_table()[context] =
            table_pointer(static_cast<u32>(reinterpret_cast<usz>(root)));

        return page_map(static_cast<paddr_t>(reinterpret_cast<usz>(root)), parent);
    }

    page_map::~page_map() {
        unlink_from_parent();

        release_address_space(_root);

        _root = 0;
    }

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent), _first_child(other._first_child),
          _next_sibling(other._next_sibling) {
        other.unlink_from_parent();

        other._root         = 0;
        other._parent       = nullptr;
        other._first_child  = nullptr;
        other._next_sibling = nullptr;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this == &other)
            return *this;

        unlink_from_parent();

        release_address_space(_root);

        _root         = other._root;
        _parent       = other._parent;
        _first_child  = other._first_child;
        _next_sibling = other._next_sibling;

        other.unlink_from_parent();

        other._root         = 0;
        other._parent       = nullptr;
        other._first_child  = nullptr;
        other._next_sibling = nullptr;

        return *this;
    }

    void page_map::unlink_from_parent() {
        if (_parent == nullptr)
            return;

        page_map** link = const_cast<page_map**>(&_parent->_first_child);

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

    void page_map::migrate_registry(page_map&) {}

    void page_map::publish_kernel_entry(usz, u64) {}

    void page_map::publish_kernel_entry_locked(usz, u64) {}

    bool page_map::slot_is_shared(usz) const {
        return false;
    }

    core::spinlock& page_map::table_lock(usz) {
        return _lock;
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz count, page_flags flags) {
        return detail::map_pages(*this, virt, phys, count, flags);
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (!valid() || (virt & (page_size - 1)) != 0 || (phys & (page_size - 1)) != 0)
            return false;

        interrupt_spinlock_guard guard(table_lock(static_cast<usz>(virt >> 24)));

        u32* root = reinterpret_cast<u32*>(static_cast<usz>(_root));

        u32& l0 = root[l0_index(virt)];

        if (l0 != 0 && !is_pointer(l0))
            return false;

        if (l0 == 0) {
            u32* l1 = allocate_l1();
            if (l1 == nullptr)
                return false;

            l0 = table_pointer(static_cast<u32>(reinterpret_cast<usz>(l1)));
        }

        u32* level1 = reinterpret_cast<u32*>(((l0 & pointer_mask) << 4));

        u32& l1 = level1[l1_index(virt)];

        if (l1 != 0 && !is_pointer(l1))
            return false;

        if (l1 == 0) {
            u32* l2 = allocate_l2();
            if (l2 == nullptr)
                return false;

            l1 = table_pointer(static_cast<u32>(reinterpret_cast<usz>(l2)));
        }

        u32* level2 = reinterpret_cast<u32*>(((l1 & pointer_mask) << 4));

        level2[l2_index(virt)] = page_entry(static_cast<u32>(phys), flags);

        flush_tlb();

        return true;
    }

    bool page_map::map_large_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        // The reference MMU walk terminates in 4 KiB PTEs; a 2 MiB mapping is
        // 512 ordinary pages.
        for (u32 offset = 0; offset < 0x200000u; offset += page_size) {
            if (!map_base_page(virt + offset, phys + offset, flags))
                return false;
        }

        return true;
    }

    bool page_map::unmap(vaddr_t virt) {
        if (!valid())
            return false;

        interrupt_spinlock_guard guard(table_lock(static_cast<usz>(virt >> 24)));

        u32* root = reinterpret_cast<u32*>(static_cast<usz>(_root));

        u32& l0 = root[l0_index(virt)];

        if (!is_pointer(l0))
            return false;

        u32* level1 = reinterpret_cast<u32*>(((l0 & pointer_mask) << 4));

        u32& l1 = level1[l1_index(virt)];

        if (!is_pointer(l1))
            return false;

        u32* level2 = reinterpret_cast<u32*>(((l1 & pointer_mask) << 4));

        u32& pte = level2[l2_index(virt)];

        if (!is_leaf(pte))
            return false;

        pte = 0;

        bool level2_empty = true;

        for (u32 index = 0; index < l2_entries; ++index) {
            if (level2[index] != 0) {
                level2_empty = false;

                break;
            }
        }

        if (level2_empty) {
            l1 = 0;

            release_table(level2);
        }

        bool level1_empty = true;

        for (u32 index = 0; index < l1_entries; ++index) {
            if (level1[index] != 0) {
                level1_empty = false;

                break;
            }
        }

        if (level1_empty) {
            l0 = 0;

            release_table(level1);
        }

        flush_tlb();

        return true;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        if (!valid())
            return false;

        interrupt_spinlock_guard guard(table_lock(static_cast<usz>(virt >> 24)));

        u32* root = reinterpret_cast<u32*>(static_cast<usz>(_root));

        u32 l0 = root[l0_index(virt)];

        if (!is_pointer(l0))
            return false;

        u32* level1 = reinterpret_cast<u32*>(((l0 & pointer_mask) << 4));

        u32 l1 = level1[l1_index(virt)];

        if (!is_pointer(l1))
            return false;

        u32* level2 = reinterpret_cast<u32*>(((l1 & pointer_mask) << 4));

        u32& pte = level2[l2_index(virt)];

        if (!is_leaf(pte))
            return false;

        const u32 physical = (pte & page_mask) << 4;

        pte = page_entry(physical, flags);

        flush_tlb();

        return true;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        if (!valid())
            return invalid;

        const u32* root = reinterpret_cast<const u32*>(static_cast<usz>(_root));

        const u32 l0 = root[l0_index(virt)];

        if (is_pointer(l0)) {
            const u32* level1 = reinterpret_cast<const u32*>(((l0 & pointer_mask) << 4));

            const u32 l1 = level1[l1_index(virt)];

            if (is_pointer(l1)) {
                const u32* level2 =
                    reinterpret_cast<const u32*>(((l1 & pointer_mask) << 4));

                const u32 pte = level2[l2_index(virt)];

                if (is_leaf(pte))
                    return static_cast<paddr_t>(((pte & page_mask) << 4) |
                                                (virt & (page_size - 1)));
            }
        }

        if (_parent != nullptr)
            return _parent->translate(virt);

        return invalid;
    }

    namespace {
        u32 leaf_entry(const page_map& map, vaddr_t virt, bool& found) {
            found = false;

            if (!map.valid())
                return 0;

            const u32* root = reinterpret_cast<const u32*>(static_cast<usz>(map.root()));

            const u32 l0 = root[(virt >> 24) & 0xffu];

            if (!is_pointer(l0))
                return 0;

            const u32* level1 = reinterpret_cast<const u32*>(((l0 & pointer_mask) << 4));

            const u32 l1 = level1[(virt >> 18) & 0x3fu];

            if (!is_pointer(l1))
                return 0;

            const u32* level2 = reinterpret_cast<const u32*>(((l1 & pointer_mask) << 4));

            const u32 pte = level2[(virt >> 12) & 0x3fu];

            if (!is_leaf(pte))
                return 0;

            found = true;

            return pte;
        }
    } // namespace

    bool page_map::writable(vaddr_t virt) const {
        bool      found = false;
        const u32 pte   = leaf_entry(*this, virt, found);

        return found && (pte & pte_write) != 0;
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        bool      found = false;
        const u32 pte   = leaf_entry(*this, virt, found);

        // ACC=5 sets no-read yet still allows a user load, so check the whole
        // access field against the SRMMU permission table.
        return found && sparc::user_accessible((pte >> 2) & 7u);
    }

    bool page_map::executable(vaddr_t virt) const {
        bool      found = false;
        const u32 pte   = leaf_entry(*this, virt, found);

        return found && (pte & pte_execute) != 0;
    }

    void page_map::activate() const {
        if (!valid())
            return;

        const u32 context = context_of_root(static_cast<u32>(_root));
        if (context != 0)
            write_register(register_context, context);
    }

    void page_map::invalidate(vaddr_t) {
        // The reference MMU has no cheap single-entry flush path the port can
        // rely on yet; flushing the whole TLB is always correct.
        flush_tlb();
    }

    namespace sparc {
        /// SRMMU fault registers for the fatal reporter.
        u32 fault_status() {
            return read_register(register_fault_status);
        }

        u32 fault_address() {
            return read_register(register_fault_address);
        }
    } // namespace sparc
} // namespace astia::arch
