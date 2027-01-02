#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/atomic.hpp>
#ifndef ASTIA_HOST_TEST
#include <astia/arch/cpu.hpp>

#include "smp.hpp"
#endif
#include <astia/arch/x86/paging.hpp>
#include <astia/mm/frame/allocator.hpp>

#ifndef ASTIA_HOST_TEST
#include "../pci/pci_mmio_policy.hpp"
#endif

extern "C" char boot_stack[];
extern "C" char boot_stack_top[];

// x86_64 4-level paging (Intel SDM Vol. 3A, "IA-32e Paging"):
//   virtual address = PML4[47:39] PDPT[38:30] PD[29:21] PT[20:12] offset[11:0]
// Each table is 4 KiB holding 512 eight-byte entries; an entry's physical
// base lives in bits 51:12 (or 51:21 / 51:30 for 2 MiB / 1 GiB pages).
//
// This file is the x86_64 implementation of the shared
// astia::arch::page_map declaration (<astia/arch/page_map.hpp>): the layout
// and semantics are arch-neutral, the entry encoding is not.
//
// Table access does not lean on a permanent physical alias:
//   - a map reaches its own root through the recursive slot only while the
//     root register of *this* CPU holds that map's root: every root reserves
//     PML4[510] pointing back at itself, so the root page sits at an address
//     derived from the window alone (see alias()). The licence is the CR3
//     value read back from the register, not a global "last activated" cache:
//     another CPU activating a map must never let this CPU walk that map
//     through the window it opened for a different one;
//   - every other table frame resolves through one of this CPU's scratch
//     pages, with separate pages for each nesting level of a table walk;
//   - only before the first activate() — during bootstrap, while the loader's
//     identity window is still live — does access fall back to the physical
//     address itself.
namespace astia::arch {
#ifdef ASTIA_HOST_TEST
    // Host tests model the other CPUs' TLBs by defining this symbol; the
    // weak default makes the production invalidation paths link unchanged.
    extern "C" void astia_host_tlb_invalidate(paddr_t root, vaddr_t virt)
        __attribute__((weak));
#endif

    namespace {
        using x86::paging::entry_cache_disable;
        using x86::paging::entry_global;
        using x86::paging::entry_huge;
        using x86::paging::entry_no_execute;
        using x86::paging::entry_pat;
        using x86::paging::entry_pat_2m;
        using x86::paging::entry_present;
        using x86::paging::entry_user;
        using x86::paging::entry_writable;
        using x86::paging::entry_write_through;

        // Physical base of a table/4 KiB page lives in bits 51:12.
        constexpr u64 address_mask = x86::paging::address_mask_4k;

        // The entry field spans bits 51:12, and MAXPHYADDR is at most 52
        // bits, so no physical address may set a bit at or above 52. A wider
        // value masked into an entry would silently alias a different frame.
        constexpr u64 max_physical_address = (1ull << 52) - 1;

        constexpr bool physical_encodable(paddr_t phys) {
            return (phys & ~max_physical_address) == 0;
        }

        // Top-level slots [256, 512) form the canonical higher half — slot
        // 256 is exactly kernel_base (0xFFFF800000000000). That is the
        // "kernel half" create() shares from a parent into a child.
        constexpr usz kernel_slot = 256;

        /// Kernel-half translations come from tables shared by every address
        /// space, so they are marked global: a CR3 write must not evict them.
        /// The low half is process-private and stays non-global.
        u64 with_kernel_global(usz slot, u64 leaf, bool local = false) {
            if (local)
                return leaf & ~entry_global;

            return slot >= kernel_slot ? leaf | entry_global : leaf;
        }

        // The one top-level slot each map keeps for itself: its entry points
        // back at the map's own root (recursive mapping; the window it opens
        // is arch::recursive_base). create() writes it after any parent copy,
        // and map/unmap refuse to operate inside the window.
        constexpr usz recursive_slot = 510;
        // Slot 508 is reserved for per-CPU scratch pages shared by every
        // address space. Slot 509 remains available to shared kernel windows
        // such as frame metadata and PCI.
        constexpr usz     scratch_pml4_slot     = 508;
        constexpr usz     scratch_cpu_limit     = 64;
        constexpr usz     scratch_slots_per_cpu = 8;
        constexpr vaddr_t table_scratch =
            0xFFFF000000000000ull | (static_cast<vaddr_t>(scratch_pml4_slot) << 39);

        /// True when `table` has no present entry at any level. An empty
        /// page table can be returned to the frame allocator.
        bool table_empty(const u64* table) {
            for (usz i = 0; i < 512; ++i) {
                if ((table[i] & entry_present) != 0)
                    return false;
            }

            return true;
        }

        void release_table(page_map& owner, paddr_t frame, u32 level);

#ifndef ASTIA_HOST_TEST
        // True once any address space has been loaded: from then on the
        // recursive and scratch windows are live. Stays false
        // before the first activate(). Across CPUs only ever transitions
        // false -> true, all of them storing the same value.
        astia::atomic<bool> paging_ready{false};
        astia::atomic<bool> frame_access_live{false};
#else
        constexpr u32 host_cpu_limit = 8;

        // Host tests model the CR3 register, one slot per CPU. They select the
        // CPU they are acting as and load roots through activate(); nothing
        // here is compiled into the kernel.
        paddr_t host_active_roots[host_cpu_limit]{};
        u32     host_current_cpu = 0;
#endif

        /// The root this CPU is actually running (CR3). Comparing against it
        /// is what confines the recursive window to the map it was opened for:
        /// CR3 is per-CPU, so a switch on another CPU cannot change it here.
        paddr_t installed_root() {
#ifdef ASTIA_HOST_TEST
            return host_active_roots[host_current_cpu];
#else
            u64 value;

            asm volatile("mov %%cr3, %0" : "=r"(value) : : "memory");

            return value & address_mask;
#endif
        }

        void install_root(paddr_t root) {
#ifdef ASTIA_HOST_TEST
            host_active_roots[host_current_cpu] = root;
#else
            paging_ready.store(true, astia::memory_order::relaxed);

            asm volatile("mov %0, %%cr3" : : "r"(root) : "memory");
            x86_64::smp::note_active_root(root);
#endif
        }

        // Serialises the parent/child registry against kernel-half slot
        // publication: create() copies the parent's kernel half and links the
        // child under this lock, and a newly populated kernel slot is copied
        // to every linked descendant under the same lock. Table allocation,
        // unlinking and empty-table release take it too, so a table cannot be
        // freed while another map is adopting or publishing it.
        core::spinlock kernel_slot_lock;

        enum class table_level {
            root,
            pdpt,
            pd,
            pt,
        };

        constexpr usz pml4_index(vaddr_t virt) {
            return (virt >> 39) & 0x1ff;
        }

        constexpr usz pdpt_index(vaddr_t virt) {
            return (virt >> 30) & 0x1ff;
        }

        constexpr usz pd_index(vaddr_t virt) {
            return (virt >> 21) & 0x1ff;
        }

        constexpr usz pt_index(vaddr_t virt) {
            return (virt >> 12) & 0x1ff;
        }

        bool is_canonical(vaddr_t virt) {
            return user_layout_policy::is_canonical(virt);
        }

        /// Translate the arch-neutral flags into an x86_64 leaf entry. A
        /// mapping is always present; page_flags::present is a call-site
        /// convention, not a way to make an absent mapping. page_flags::device
        /// has no x86_64 encoding and is intentionally a no-op here.
        u64 to_leaf(page_flags flags) {
            return x86::paging::leaf_bits(flags);
        }

        /// The 2 MiB variant: PS occupies bit 7, so PAT moves to bit 12
        /// (unlike a 4 KiB leaf, where bit 7 is PAT).  Without the move a
        /// write-combining request would set PS twice and silently lose WC.
        u64 to_leaf_2m(page_flags flags) {
            u64 bits = x86::paging::leaf_bits(flags);

            if (has_flag(flags, page_flags::write_combining))
                bits = (bits & ~static_cast<u64>(entry_pat)) | entry_pat_2m;

            return bits;
        }

#ifndef ASTIA_HOST_TEST
        /// Virtual address of the table page at `level` on the path to
        /// `virt` inside the *running* map — meaningful only while that path
        /// is present, which every caller arranges (create, an already
        /// checked/created entry further up, or the self-entry). The first
        /// index must select the recursive slot — that is what enters the
        /// window — so the remaining three form a fixed pattern per level:
        ///   root: rec rec rec rec      pdpt: rec rec rec pml4(v)
        ///   pd:   rec rec pml4 pdpt    pt:   rec pml4 pdpt pd
        vaddr_t alias(table_level level, vaddr_t virt) {
            const u64 rec = recursive_slot;
            u64       a2  = rec;
            u64       a3  = rec;
            u64       a4  = rec;

            switch (level) {
            case table_level::root:
                break;
            case table_level::pdpt:
                a4 = pml4_index(virt);
                break;
            case table_level::pd:
                a3 = pml4_index(virt);
                a4 = pdpt_index(virt);
                break;
            case table_level::pt:
                a2 = pml4_index(virt);
                a3 = pdpt_index(virt);
                a4 = pd_index(virt);
                break;
            }

            return recursive_base | (a2 << 30) | (a3 << 21) | (a4 << 12);
        }
#endif

#ifndef ASTIA_HOST_TEST
        usz scratch_cpu() {
            const u32 index = cpu::current_index();

            return index < scratch_cpu_limit ? index : 0;
        }

        usz scratch_index(table_level level) {
            switch (level) {
            case table_level::root:
                return 0;
            case table_level::pdpt:
                return 1;
            case table_level::pd:
                return 2;
            case table_level::pt:
                return 3;
            }

            return 0;
        }

        vaddr_t scratch_address(usz index) {
            return table_scratch +
                   static_cast<vaddr_t>(scratch_cpu() * scratch_slots_per_cpu + index) *
                       mm::page_size;
        }

        u64& scratch_pte(usz index) {
            const vaddr_t address = scratch_address(index);

            return reinterpret_cast<u64*>(
                alias(table_level::pt, address))[pt_index(address)];
        }
#endif

        u64* scratch_frame(paddr_t phys, usz index) {
#ifdef ASTIA_HOST_TEST
            (void) index;

            return reinterpret_cast<u64*>(phys);
#else
            if (!paging_ready.load(astia::memory_order::relaxed))
                return reinterpret_cast<u64*>(phys);

            scratch_pte(index) =
                (phys & address_mask) | entry_present | entry_writable | entry_no_execute;

            page_map::invalidate(scratch_address(index));

            return reinterpret_cast<u64*>(scratch_address(index));
#endif
        }

        /// A table frame as a pointer. Active maps use their recursive window;
        /// inactive maps use one of the current CPU's scratch pages.
        u64* table_ptr(const page_map& owner, paddr_t phys, table_level level) {
#ifdef ASTIA_HOST_TEST
            (void) owner;
            (void) level;

            return reinterpret_cast<u64*>(phys);
#else
            if (paging_ready.load(astia::memory_order::relaxed) &&
                owner.root() == installed_root())
                return reinterpret_cast<u64*>(alias(level, 0));

            return scratch_frame(phys, scratch_index(level));
#endif
        }

        u64 alloc_table_frame();

        /// Make the scratch hierarchy part of `map` if its parent did not
        /// already provide it. This runs before activation for the kernel root
        /// through the loader's identity window and otherwise edits the new
        /// root through the currently active map's scratch pages.
        bool prepare_scratch_path(page_map& map) {
#ifdef ASTIA_HOST_TEST
            (void) map;

            return true;
#else
            const bool ready = paging_ready.load(astia::memory_order::relaxed);

            u64* root =
                ready ? scratch_frame(map.root(), 4) : reinterpret_cast<u64*>(map.root());

            if (root == nullptr)
                return false;

            if ((root[scratch_pml4_slot] & entry_present) != 0)
                return true;

            const u64 pdpt_frame = alloc_table_frame();
            const u64 pd_frame   = pdpt_frame == mm::allocator::invalid_frame
                                       ? mm::allocator::invalid_frame
                                       : alloc_table_frame();
            const u64 pt_frame   = pd_frame == mm::allocator::invalid_frame
                                       ? mm::allocator::invalid_frame
                                       : alloc_table_frame();

            if (pdpt_frame == mm::allocator::invalid_frame ||
                pd_frame == mm::allocator::invalid_frame ||
                pt_frame == mm::allocator::invalid_frame) {
                if (pt_frame != mm::allocator::invalid_frame)
                    mm::kernel_frames().release(pt_frame);

                if (pd_frame != mm::allocator::invalid_frame)
                    mm::kernel_frames().release(pd_frame);

                if (pdpt_frame != mm::allocator::invalid_frame)
                    mm::kernel_frames().release(pdpt_frame);

                return false;
            }

            u64* pdpt =
                ready ? scratch_frame(pdpt_frame, 5) : reinterpret_cast<u64*>(pdpt_frame);
            u64* pd =
                ready ? scratch_frame(pd_frame, 6) : reinterpret_cast<u64*>(pd_frame);

            root[scratch_pml4_slot] = pdpt_frame | entry_present | entry_writable;
            pdpt[0]                 = pd_frame | entry_present | entry_writable;
            pd[0]                   = pt_frame | entry_present | entry_writable;

            return true;
#endif
        }

        /// `owner`'s root-table page. The recursive alias is valid only when
        /// this CPU's root register holds `owner` — then the window it walks
        /// was opened by that map, on this CPU.
        u64* root_table(const page_map& owner) {
#ifdef ASTIA_HOST_TEST
            if (owner.root() == installed_root()) {
                // A user process cannot map recursive_base; model the window
                // as the page the simulated root register points at.
                return reinterpret_cast<u64*>(installed_root());
            }
#else
            if (paging_ready.load(astia::memory_order::relaxed) &&
                owner.root() == installed_root())
                return reinterpret_cast<u64*>(alias(table_level::root, 0));
#endif

            return table_ptr(owner, owner.root(), table_level::root);
        }

        bool map_boot_stack(page_map& map, const page_map* parent) {
#ifdef ASTIA_HOST_TEST
            (void) map;
            (void) parent;

            return true;
#else
            if (parent == nullptr || !parent->valid())
                return true;

            const vaddr_t first = reinterpret_cast<vaddr_t>(boot_stack) & ~mm::page_mask;
            const vaddr_t last =
                (reinterpret_cast<vaddr_t>(boot_stack_top) - 1) & ~mm::page_mask;

            for (vaddr_t virt = first;; virt += mm::page_size) {
                const paddr_t phys = parent->translate(virt);

                if (phys == page_map::invalid ||
                    !map.map(virt, phys, 1, page_flags::present | page_flags::writable))
                    return false;

                if (virt == last)
                    return true;
            }
#endif
        }

        /// The next-level table on `virt`'s walk, given the entry pointing
        /// at it (which the caller has verified present or just created).
        /// The table frame is reached through the current CPU's scratch page
        /// when the owner is not active.
        u64* next_table(const page_map& owner, vaddr_t virt, table_level level,
                        u64 entry) {
#ifndef ASTIA_HOST_TEST
            if (paging_ready.load(astia::memory_order::relaxed) &&
                owner.root() == installed_root()) {
                const vaddr_t address = alias(level, virt);

                // A newly published table entry can replace a cached
                // non-present recursive translation. Drop that translation
                // before dereferencing the alias.
                page_map::invalidate(address);

                return reinterpret_cast<u64*>(address);
            }
#else
            (void) virt;
#endif

            return table_ptr(owner, entry & address_mask, level);
        }

        /// Page-table frames are reached through the boot identity window
        /// until the scratch hierarchy is active, so the frames used before
        /// that must stay inside it. After activation the whole of RAM is
        /// available through scratch pages.
        u64 alloc_table_frame() {
#ifdef ASTIA_HOST_TEST
            return mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);
#else
            if (frame_access_live.load(astia::memory_order::relaxed))
                return mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

            return mm::kernel_frames().alloc(1, mm::frame_flags::zeroed,
                                             x86_64::pci_identity_window_size);
#endif
        }

        /// Return the next-level table for `entry`, allocating and zeroing it
        /// (and setting PRESENT|RW, plus USER when requested) when absent.
        /// Returns nullptr if a huge page is in the way or allocation fails.
        u64* ensure_table(const page_map& owner, vaddr_t virt, table_level level,
                          u64& entry, page_flags flags) {
            if ((entry & entry_present) != 0) {
                if ((entry & entry_huge) != 0)
                    return nullptr;

                if (has_flag(flags, page_flags::user))
                    entry |= entry_user;

                return next_table(owner, virt, level, entry);
            }

            const u64 frame = alloc_table_frame();

            if (frame == mm::allocator::invalid_frame)
                return nullptr;

            entry = (frame & address_mask) | entry_present | entry_writable |
                    (has_flag(flags, page_flags::user) ? entry_user : 0);

            return next_table(owner, virt, level, entry);
        }

        /// Turn a 2 MiB leaf entry into a page table full of 4 KiB entries.
        bool split_2m(const page_map& owner, vaddr_t virt, u64& pde) {
            const u64 base = pde & (~0ull << 21);
            const u64 inherited =
                pde & (entry_writable | entry_user | entry_write_through |
                       entry_cache_disable | entry_global | entry_no_execute);

            const u64 frame = alloc_table_frame();

            if (frame == mm::allocator::invalid_frame)
                return false;

            // Publish the entry first so the new table is reachable through
            // the recursive window too, then fill it.
            pde = (frame & address_mask) | inherited | entry_present;

            u64* table = next_table(owner, virt, table_level::pt, pde);

            for (usz i = 0; i < 512; ++i) {
                table[i] = (base + static_cast<u64>(i) * mm::page_size) | inherited |
                           entry_present;
            }

            return true;
        }

        /// Other CPUs only need to act when a translation they may have
        /// cached stops being valid: the entry was present before the write,
        /// or a 2 MiB entry covering it was just split. A fresh mapping has
        /// no cached translation to drop.
        void commit_leaf_change(const page_map& owner, vaddr_t virt, bool was_cached,
                                bool remote = true) {
            if (!was_cached)
                return;

            page_map::invalidate(virt);

            if (!remote)
                return;

#ifdef ASTIA_HOST_TEST
            if (astia_host_tlb_invalidate != nullptr)
                astia_host_tlb_invalidate(owner.root(), virt);
#else
            x86_64::smp::shootdown_tlb(owner.root(), virt,
                                       pml4_index(virt) >= kernel_slot);
#endif
        }

        void release_table(page_map& owner, paddr_t frame, u32 level) {
            const table_level table   = level == 3   ? table_level::pdpt
                                        : level == 2 ? table_level::pd
                                                     : table_level::pt;
            auto*             entries = table_ptr(owner, frame, table);

            if (entries == nullptr)
                return;

            if (level > 1) {
                for (usz i = 0; i < 512; ++i) {
                    const u64 entry = entries[i];

                    if ((entry & entry_present) == 0 || (entry & entry_huge) != 0)
                        continue;

                    release_table(owner, entry & address_mask, level - 1);
                }
            }

            mm::kernel_frames().release(frame);
        }
    } // namespace

    void* physical_frame_access(paddr_t physical) {
#ifdef ASTIA_HOST_TEST
        return reinterpret_cast<void*>(physical);
#else
        if (!paging_ready.load(astia::memory_order::relaxed))
            return reinterpret_cast<void*>(physical);

        return scratch_frame(physical, scratch_slots_per_cpu - 1);
#endif
    }

    void enable_physical_frame_access() {
#ifndef ASTIA_HOST_TEST
        frame_access_live.store(true, astia::memory_order::release);
#endif
    }

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent), _first_child(other._first_child),
          _next_sibling(other._next_sibling), _window_base(other._window_base),
          _window_end(other._window_end) {
        migrate_registry(other);

        other._root         = 0;
        other._parent       = nullptr;
        other._first_child  = nullptr;
        other._next_sibling = nullptr;
        other._window_base  = 0;
        other._window_end   = 0;
    }

    page_map::~page_map() {
        if (!valid())
            return;

        unlink_from_parent();
#ifndef ASTIA_HOST_TEST
        interrupt_guard gate;
#endif
        u64* root = root_table(*this);

        for (usz i = 0; i < kernel_slot; ++i) {
            const u64 entry = root[i];

            if ((entry & entry_present) != 0 && (entry & entry_huge) == 0)
                release_table(*this, entry & address_mask, 3);
        }

        const u64 scratch = root[scratch_pml4_slot];

        if ((scratch & entry_present) != 0 && (scratch & entry_huge) == 0 &&
            !slot_is_shared(scratch_pml4_slot))
            release_table(*this, scratch & address_mask, 3);

        mm::kernel_frames().release(_root);

        _root   = 0;
        _parent = nullptr;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this != &other) {
            page_map old(static_cast<page_map&&>(*this));

            _root         = other._root;
            _parent       = other._parent;
            _first_child  = other._first_child;
            _next_sibling = other._next_sibling;
            _window_base  = other._window_base;
            _window_end   = other._window_end;

            migrate_registry(other);

            other._root         = 0;
            other._parent       = nullptr;
            other._first_child  = nullptr;
            other._next_sibling = nullptr;
            other._window_base  = 0;
            other._window_end   = 0;
        }

        return *this;
    }

    void page_map::migrate_registry(page_map& source) {
        interrupt_spinlock_guard guard(kernel_slot_lock);

        if (source._parent != nullptr) {
            auto*     parent = const_cast<page_map*>(source._parent);
            page_map* link   = parent->_first_child;

            if (link == &source) {
                parent->_first_child = this;
            }
            else {
                while (link != nullptr && link->_next_sibling != &source) {
                    link = link->_next_sibling;
                }

                if (link != nullptr)
                    link->_next_sibling = this;
            }
        }

        for (page_map* child = _first_child; child != nullptr;
             child           = child->_next_sibling) {
            child->_parent = this;
        }

        source._first_child  = nullptr;
        source._next_sibling = nullptr;
    }

    void page_map::unlink_from_parent() {
        if (_parent == nullptr)
            return;

        interrupt_spinlock_guard guard(kernel_slot_lock);

        auto*     parent = const_cast<page_map*>(_parent);
        page_map* link   = parent->_first_child;

        if (link == this) {
            parent->_first_child = _next_sibling;
        }
        else {
            while (link != nullptr && link->_next_sibling != this) {
                link = link->_next_sibling;
            }

            if (link != nullptr)
                link->_next_sibling = _next_sibling;
        }

        _next_sibling = nullptr;
    }

    /// Caller holds kernel_slot_lock. A kernel-half top-level entry is shared
    /// with the parent and children by create()/publish_kernel_entry(), so the
    /// table frame it points at must survive while any of them still use it.
    core::spinlock& page_map::table_lock(usz slot) {
        // Kernel-half tables are shared between maps through the registry,
        // so their mutations need the global lock.  User-half tables belong
        // to this map alone.
        return slot >= kernel_slot ? kernel_slot_lock : _lock;
    }

    bool page_map::slot_is_shared(usz slot) const {
        const u64 entry = root_table(*this)[slot];

        if ((entry & entry_present) == 0)
            return false;

        if (_parent != nullptr && root_table(*_parent)[slot] == entry)
            return true;

        for (const page_map* child = _first_child; child != nullptr;
             child                 = child->_next_sibling) {
            if (root_table(*child)[slot] == entry)
                return true;
        }

        return false;
    }

    void page_map::publish_kernel_entry(usz slot, u64 entry) {
        interrupt_spinlock_guard guard(kernel_slot_lock);

        publish_kernel_entry_locked(slot, entry);
    }

    void page_map::publish_kernel_entry_locked(usz slot, u64 entry) {
        root_table(*this)[slot] = entry;

        for (page_map* child = _first_child; child != nullptr;
             child           = child->_next_sibling) {
            child->publish_kernel_entry_locked(slot, entry);
        }
    }

    page_map page_map::create(const page_map* parent) {
        const u64 frame = alloc_table_frame();

        if (frame == mm::allocator::invalid_frame)
            return page_map{};

        page_map map(frame, parent);
        u64*     dst = root_table(map);

        if (parent != nullptr && parent->valid()) {
            // Share the parent's kernel-half top-level entries and link this
            // map into the parent's registry under one lock: a slot the
            // kernel populates concurrently is then either copied here or
            // published to this map after it is linked, never missed.
            interrupt_spinlock_guard guard(kernel_slot_lock);
            const u64*               src = scratch_frame(parent->root(), 5);

            for (usz i = kernel_slot; i < 512; ++i) {
                dst[i] = src[i];
            }

            auto* parent_map = const_cast<page_map*>(parent);

            map._next_sibling        = parent_map->_first_child;
            parent_map->_first_child = &map;
        }

        if (!prepare_scratch_path(map)) {
            mm::kernel_frames().release(frame);

            return page_map{};
        }

        // The recursive slot is never shared: each map points it back at its
        // *own* root (overwriting anything inherited above), so walking the
        // recursive window through this map addresses this map's tables.
        dst[recursive_slot] = (frame & address_mask) | entry_present | entry_writable;

        if (!map_boot_stack(map, parent))
            return page_map{};

        return map;
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (!valid() || !is_canonical(virt))
            return false;

        if ((virt & 0xfff) != 0 || (phys & 0xfff) != 0)
            return false;

        if (!physical_encodable(phys))
            return false;

        if (pml4_index(virt) == recursive_slot || pml4_index(virt) == scratch_pml4_slot) {
            return false; // reserved for page-table access windows
        }

        const usz slot = pml4_index(virt);

        bool       split  = false;
        bool       cached = false;
        const bool local  = has_flag(flags, page_flags::local);

#ifndef ASTIA_HOST_TEST
        // A hot remap usually targets a hierarchy that already exists.
        // While this map is active, recursive aliases avoid three direct-map
        // walks and the table-frame conversions. Missing tables and huge
        // mappings fall through to the allocating path below.
        if (paging_ready.load(astia::memory_order::relaxed) &&
            installed_root() == _root) {
            if (local) {
                // A local physical-window lease owns this slot exclusively.
                // Its leaf keeps the hierarchy alive, so the remap can avoid
                // the global kernel-slot lock and interrupt masking.
                u64* pml4 = root_table(*this);

                u64 pml4e = pml4[slot];

                if ((pml4e & entry_present) != 0 && (pml4e & entry_huge) == 0) {
                    u64* pdpt = reinterpret_cast<u64*>(alias(table_level::pdpt, virt));

                    u64 pdpe = pdpt[pdpt_index(virt)];

                    if ((pdpe & entry_present) != 0 && (pdpe & entry_huge) == 0) {
                        u64* pd = reinterpret_cast<u64*>(alias(table_level::pd, virt));

                        u64 pde = pd[pd_index(virt)];

                        if ((pde & entry_present) != 0 && (pde & entry_huge) == 0) {
                            u64* pt =
                                reinterpret_cast<u64*>(alias(table_level::pt, virt));

                            u64& pte = pt[pt_index(virt)];

                            const u64 previous = pte;
                            const u64 leaf     = (phys & address_mask) | to_leaf(flags);

                            pte = leaf;

                            commit_leaf_change(*this, virt, previous != leaf, false);

                            return true;
                        }
                    }
                }
            }

            bool handled = false;

            {
                interrupt_spinlock_guard guard(table_lock(slot));

                u64* pml4 = root_table(*this);

                u64 pml4e = pml4[slot];

                if ((pml4e & entry_present) != 0 && (pml4e & entry_huge) == 0) {
                    u64* pdpt = reinterpret_cast<u64*>(alias(table_level::pdpt, virt));

                    u64 pdpe = pdpt[pdpt_index(virt)];

                    if ((pdpe & entry_present) != 0 && (pdpe & entry_huge) == 0) {
                        u64* pd = reinterpret_cast<u64*>(alias(table_level::pd, virt));

                        u64 pde = pd[pd_index(virt)];

                        if ((pde & entry_present) != 0 && (pde & entry_huge) == 0) {
                            u64* pt =
                                reinterpret_cast<u64*>(alias(table_level::pt, virt));

                            u64& pte = pt[pt_index(virt)];

                            const u64 previous = pte;
                            const u64 leaf     = with_kernel_global(
                                slot, (phys & address_mask) | to_leaf(flags), local);

                            pte     = leaf;
                            cached  = previous != leaf;
                            handled = true;
                        }
                    }
                }
            }

            if (handled) {
                commit_leaf_change(*this, virt, cached, !local);

                return true;
            }
        }
#endif

        {
            interrupt_spinlock_guard guard(table_lock(slot));

            u64* pml4 = root_table(*this);

            const bool new_kernel_slot =
                slot >= kernel_slot && (pml4[slot] & entry_present) == 0;

            u64* pdpt = ensure_table(*this, virt, table_level::pdpt, pml4[slot], flags);
            if (pdpt == nullptr)
                return false;

            if (new_kernel_slot)
                publish_kernel_entry_locked(slot, pml4[slot]);

            u64* pd =
                ensure_table(*this, virt, table_level::pd, pdpt[pdpt_index(virt)], flags);
            if (pd == nullptr)
                return false;

            u64& pde = pd[pd_index(virt)];

            if ((pde & (entry_present | entry_huge)) == (entry_present | entry_huge)) {
                if (!split_2m(*this, virt, pde))
                    return false;

                split = true;
            }

            u64* pt = ensure_table(*this, virt, table_level::pt, pde, flags);
            if (pt == nullptr)
                return false;

            u64& pte = pt[pt_index(virt)];

            const u64 previous = pte;
            const u64 leaf =
                with_kernel_global(slot, (phys & address_mask) | to_leaf(flags), local);

            pte = leaf;

            cached = split || ((previous & entry_present) != 0 && previous != leaf);
        }

        commit_leaf_change(*this, virt, cached, !local);

        return true;
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz pages, page_flags flags) {
        if (!valid() || pages == 0 || !is_canonical(virt) ||
            (virt & mm::page_mask) != 0 || (phys & mm::page_mask) != 0)
            return false;

        if (pages > (~u64{0} - virt) / mm::page_size)
            return false;

        const u64 last_virt = virt + (static_cast<u64>(pages) - 1) * mm::page_size;

        if (!is_canonical(last_virt))
            return false;

        if (pages > (~u64{0} - phys) / mm::page_size)
            return false;

        constexpr usz large_pages = (2ull << 20) / mm::page_size;

        if (has_flag(flags, page_flags::large) && pages >= large_pages &&
            ((virt & ((2ull << 20) - 1)) != 0 || (phys & ((2ull << 20) - 1)) != 0))
            return false;

        const u64 last_phys = phys + (static_cast<u64>(pages) - 1) * mm::page_size;

        if (!physical_encodable(last_phys))
            return false;

        const usz first_slot = pml4_index(virt);
        const usz last_slot  = pml4_index(last_virt);

        if ((first_slot <= recursive_slot && recursive_slot <= last_slot) ||
            (first_slot <= scratch_pml4_slot && scratch_pml4_slot <= last_slot))
            return false;

        const bool local  = has_flag(flags, page_flags::local);
        usz        mapped = 0;

        while (mapped < pages) {
            const vaddr_t current_virt = virt + static_cast<u64>(mapped) * mm::page_size;
            const paddr_t current_phys = phys + static_cast<u64>(mapped) * mm::page_size;

            if (has_flag(flags, page_flags::large) && pages - mapped >= large_pages &&
                (current_virt & ((2ull << 20) - 1)) == 0 &&
                (current_phys & ((2ull << 20) - 1)) == 0) {
                if (!map_large_page(current_virt, current_phys, flags))
                    return false;

                mapped += large_pages;

                continue;
            }

            const usz chunk_limit =
                static_cast<usz>((2ull << 20) - (current_virt & ((2ull << 20) - 1))) /
                mm::page_size;
            const usz chunk = pages - mapped < chunk_limit ? pages - mapped : chunk_limit;
            bool      cached[512]{};
            bool      split = false;

            {
                const usz slot = pml4_index(current_virt);

                interrupt_spinlock_guard guard(table_lock(slot));
                u64*                     pml4 = root_table(*this);

                const bool new_kernel_slot =
                    slot >= kernel_slot && (pml4[slot] & entry_present) == 0;

                u64* pdpt = ensure_table(*this, current_virt, table_level::pdpt,
                                         pml4[slot], flags);
                if (pdpt == nullptr)
                    return false;

                if (new_kernel_slot)
                    publish_kernel_entry_locked(slot, pml4[slot]);

                u64* pd = ensure_table(*this, current_virt, table_level::pd,
                                       pdpt[pdpt_index(current_virt)], flags);
                if (pd == nullptr)
                    return false;

                u64& pde = pd[pd_index(current_virt)];

                if ((pde & (entry_present | entry_huge)) ==
                    (entry_present | entry_huge)) {
                    if (!split_2m(*this, current_virt, pde))
                        return false;

                    split = true;
                }

                u64* pt = ensure_table(*this, current_virt, table_level::pt, pde, flags);
                if (pt == nullptr)
                    return false;

                for (usz index = 0; index < chunk; ++index) {
                    const u64 previous = pt[pt_index(current_virt) + index];
                    const u64 leaf     = with_kernel_global(
                        slot,
                        (current_phys + static_cast<u64>(index) * mm::page_size) |
                            to_leaf(flags),
                        local);

                    pt[pt_index(current_virt) + index] = leaf;
                    cached[index] =
                        split || ((previous & entry_present) != 0 && previous != leaf);
                }
            }

            for (usz index = 0; index < chunk; ++index) {
                if (cached[index])
                    commit_leaf_change(
                        *this, current_virt + static_cast<u64>(index) * mm::page_size,
                        true, !local);
            }

            mapped += chunk;
        }

        return true;
    }

    bool page_map::map_large_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (!valid() || !is_canonical(virt))
            return false;

        if ((virt & 0x1fffff) != 0 || (phys & 0x1fffff) != 0)
            return false;

        if (!physical_encodable(phys))
            return false;

        if (pml4_index(virt) == recursive_slot || pml4_index(virt) == scratch_pml4_slot) {
            return false; // reserved for page-table access windows
        }

        const usz slot = pml4_index(virt);

        bool cached = false;

        {
            interrupt_spinlock_guard guard(table_lock(slot));

            u64* pml4 = root_table(*this);

            const bool new_kernel_slot =
                slot >= kernel_slot && (pml4[slot] & entry_present) == 0;

            u64* pdpt = ensure_table(*this, virt, table_level::pdpt, pml4[slot], flags);
            if (pdpt == nullptr)
                return false;

            if (new_kernel_slot)
                publish_kernel_entry_locked(slot, pml4[slot]);

            u64& pdpe = pdpt[pdpt_index(virt)];

            if ((pdpe & (entry_present | entry_huge)) == (entry_present | entry_huge)) {
                return false; // 1 GiB page in the way; not supported.
            }

            u64* pd = ensure_table(*this, virt, table_level::pd, pdpe, flags);
            if (pd == nullptr)
                return false;

            u64& pde = pd[pd_index(virt)];

            const u64 previous = pde;
            const u64 leaf     = with_kernel_global(slot, (phys & (~0ull << 21)) |
                                                              to_leaf_2m(flags) | entry_huge);

            if ((previous & entry_present) != 0 && (previous & entry_huge) == 0) {
                return false; // a 4 KiB table already covers this 2 MiB slot.
            }

            pde = leaf;

            cached = (previous & entry_present) != 0 && previous != leaf;
        }

        commit_leaf_change(*this, virt, cached);

        return true;
    }

    bool page_map::unmap(vaddr_t virt) {
        if (!valid() || !is_canonical(virt))
            return false;

        if (pml4_index(virt) == recursive_slot || pml4_index(virt) == scratch_pml4_slot) {
            return false; // reserved for page-table access windows
        }

        // A prepared window's tables are pinned for the map's lifetime.
        if (in_window(virt))
            return false;

        const usz slot = pml4_index(virt);

        {
            interrupt_spinlock_guard guard(table_lock(slot));

            u64& pml4e = root_table(*this)[slot];

            if ((pml4e & entry_present) == 0)
                return false;

            u64* pdpt = next_table(*this, virt, table_level::pdpt, pml4e);

            u64& pdpe = pdpt[pdpt_index(virt)];

            if ((pdpe & (entry_present | entry_huge)) != entry_present)
                return false;

            u64* pd = next_table(*this, virt, table_level::pd, pdpe);

            u64& pde = pd[pd_index(virt)];

            if ((pde & (entry_present | entry_huge)) != entry_present)
                return false;

            const u64 pt_frame = pde & address_mask;

            u64* pt = next_table(*this, virt, table_level::pt, pde);

            u64& pte = pt[pt_index(virt)];

            if ((pte & entry_present) == 0)
                return false;

            pte = 0;

            if (table_empty(pt)) {
                const u64 pd_frame = pdpe & address_mask;

                pde = 0;

                mm::kernel_frames().release(pt_frame);

                if (table_empty(pd)) {
                    const u64 pdpt_frame = pml4e & address_mask;

                    pdpe = 0;

                    mm::kernel_frames().release(pd_frame);

                    if (table_empty(pdpt) &&
                        (slot < kernel_slot || !slot_is_shared(slot))) {
                        pml4e = 0;

                        mm::kernel_frames().release(pdpt_frame);
                    }
                }
            }
        }

        commit_leaf_change(*this, virt, true);

        return true;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        if (!valid() || !is_canonical(virt) || (virt & 0xfff) != 0)
            return false;

        if (pml4_index(virt) == recursive_slot || pml4_index(virt) == scratch_pml4_slot)
            return false;

        const usz slot = pml4_index(virt);

        bool cached = false;

        {
            interrupt_spinlock_guard guard(table_lock(slot));

            const u64 pml4e = root_table(*this)[slot];

            if ((pml4e & entry_present) == 0)
                return false;

            const u64 pdpe =
                next_table(*this, virt, table_level::pdpt, pml4e)[pdpt_index(virt)];

            if ((pdpe & (entry_present | entry_huge)) != entry_present)
                return false;

            const u64 pde =
                next_table(*this, virt, table_level::pd, pdpe)[pd_index(virt)];

            if ((pde & (entry_present | entry_huge)) != entry_present)
                return false;

            u64& pte = next_table(*this, virt, table_level::pt, pde)[pt_index(virt)];

            const u64 previous = pte;

            if ((previous & entry_present) == 0)
                return false;

            const u64 leaf =
                with_kernel_global(slot, (previous & address_mask) | to_leaf(flags));

            pte = leaf;

            cached = previous != leaf;
        }

        commit_leaf_change(*this, virt, cached);

        return true;
    }

    bool page_map::prepare_window(vaddr_t base, usz pages) {
        if (!valid() || pages == 0)
            return false;

        if (pages > (~vaddr_t{0} - base) / mm::page_size)
            return false;

        const vaddr_t end = base + pages * mm::page_size;

        if ((base & mm::page_mask) != 0 || (end & mm::page_mask) != 0)
            return false;

        if (!is_canonical(base) || !is_canonical(end - 1))
            return false;

        constexpr u64 block = 2ull << 20;

        // One window per map.  A repeat request must stay inside it, except
        // that the window may grow from its base: the new chunks are
        // prepared before the end is published.
        vaddr_t from = base;

        if (_window_end != _window_base) {
            if (base >= _window_base && end <= _window_end)
                return true;

            if (base != _window_base || end < _window_end)
                return false;

            from = _window_end;
        }

        const vaddr_t first = from & ~(block - 1);
        const vaddr_t last  = (end + block - 1) & ~(block - 1);

        constexpr page_flags table_flags = page_flags::present | page_flags::writable;

        for (vaddr_t virt = first; virt < last; virt += block) {
            const usz slot = pml4_index(virt);

            if (slot == recursive_slot || slot == scratch_pml4_slot)
                return false;

            bool cached = false;

            {
                interrupt_spinlock_guard guard(table_lock(slot));

                u64* const pml4 = root_table(*this);

                const bool new_kernel_slot =
                    slot >= kernel_slot && (pml4[slot] & entry_present) == 0;

                u64* const pdpt =
                    ensure_table(*this, virt, table_level::pdpt, pml4[slot], table_flags);
                if (pdpt == nullptr)
                    return false;

                if (new_kernel_slot)
                    publish_kernel_entry_locked(slot, pml4[slot]);

                u64* const pd = ensure_table(*this, virt, table_level::pd,
                                             pdpt[pdpt_index(virt)], table_flags);
                if (pd == nullptr)
                    return false;

                u64& pde = pd[pd_index(virt)];

                if ((pde & (entry_present | entry_huge)) ==
                    (entry_present | entry_huge)) {
                    if (!split_2m(*this, virt, pde))
                        return false;

                    cached = true;
                }

                if (ensure_table(*this, virt, table_level::pt, pde, table_flags) ==
                    nullptr)
                    return false;
            }

            if (cached)
                commit_leaf_change(*this, virt, true);
        }

        _window_base = base;

        atomic_ref<vaddr_t>(_window_end).store(end, memory_order::release);

        return true;
    }

    page_map::leaf_install page_map::install_leaf(vaddr_t virt, paddr_t phys,
                                                  page_flags flags) {
        if (!valid() || !is_canonical(virt) || (virt & mm::page_mask) != 0 ||
            (phys & mm::page_mask) != 0 || !physical_encodable(phys))
            return leaf_install::bad_address;

        if (!in_window(virt))
            return leaf_install::no_table;

        const u64 pml4e = root_table(*this)[pml4_index(virt)];

        if ((pml4e & entry_present) == 0)
            return leaf_install::no_table;

        const u64 pdpe =
            next_table(*this, virt, table_level::pdpt, pml4e)[pdpt_index(virt)];

        if ((pdpe & (entry_present | entry_huge)) != entry_present)
            return leaf_install::no_table;

        const u64 pde = next_table(*this, virt, table_level::pd, pdpe)[pd_index(virt)];

        if ((pde & (entry_present | entry_huge)) != entry_present)
            return leaf_install::no_table;

        u64& pte = next_table(*this, virt, table_level::pt, pde)[pt_index(virt)];

        const u64 leaf = (phys & address_mask) | to_leaf(flags);

        u64 expected = 0;

        // The entry was not present, so no CPU can hold a translation for it:
        // the CAS is the whole update, no shootdown needed.
        if (atomic_ref<u64>(pte).compare_exchange_strong(
                expected, leaf, memory_order::acq_rel, memory_order::acquire))
            return leaf_install::installed;

        return leaf_install::already_present;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        if (!valid() || !is_canonical(virt))
            return invalid;

        const u64 pml4e = root_table(*this)[pml4_index(virt)];

        if ((pml4e & entry_present) == 0) {
            // Nothing of our own here. Only the kernel half is shared through
            // the parent registry (a kernel slot populated after this map was
            // created); a user mapping in the parent is never this map's.
            if (_parent != nullptr && pml4_index(virt) >= kernel_slot)
                return _parent->translate(virt);

            return invalid;
        }

        const u64 pdpe =
            next_table(*this, virt, table_level::pdpt, pml4e)[pdpt_index(virt)];

        if ((pdpe & entry_present) == 0)
            return invalid;

        if ((pdpe & entry_huge) != 0)
            return (pdpe & (~0ull << 30)) | (virt & 0x3fffffff);

        const u64 pde = next_table(*this, virt, table_level::pd, pdpe)[pd_index(virt)];

        if ((pde & entry_present) == 0)
            return invalid;

        if ((pde & entry_huge) != 0)
            return (pde & (~0ull << 21)) | (virt & 0x1fffff);

        const u64 pte = next_table(*this, virt, table_level::pt, pde)[pt_index(virt)];

        if ((pte & entry_present) == 0)
            return invalid;

        return (pte & address_mask) | (virt & 0xfff);
    }

    bool page_map::writable(vaddr_t virt) const {
        if (!valid() || !is_canonical(virt))
            return false;

        const u64 pml4e = root_table(*this)[pml4_index(virt)];

        if ((pml4e & entry_present) == 0)
            return _parent != nullptr && pml4_index(virt) >= kernel_slot &&
                   _parent->writable(virt);

        const u64 pdpe =
            next_table(*this, virt, table_level::pdpt, pml4e)[pdpt_index(virt)];

        if ((pdpe & entry_present) == 0)
            return false;

        if ((pdpe & entry_huge) != 0)
            return (pdpe & entry_writable) != 0;

        const u64 pde = next_table(*this, virt, table_level::pd, pdpe)[pd_index(virt)];

        if ((pde & entry_present) == 0)
            return false;

        if ((pde & entry_huge) != 0)
            return (pde & entry_writable) != 0;

        const u64 pte = next_table(*this, virt, table_level::pt, pde)[pt_index(virt)];

        return (pte & (entry_present | entry_writable)) ==
               (entry_present | entry_writable);
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        if (!valid() || !is_canonical(virt))
            return false;

        const u64 pml4e = root_table(*this)[pml4_index(virt)];

        if ((pml4e & (entry_present | entry_user)) != (entry_present | entry_user))
            return false;

        const u64 pdpe =
            next_table(*this, virt, table_level::pdpt, pml4e)[pdpt_index(virt)];

        if ((pdpe & (entry_present | entry_user)) != (entry_present | entry_user))
            return false;

        if ((pdpe & entry_huge) != 0)
            return true;

        const u64 pde = next_table(*this, virt, table_level::pd, pdpe)[pd_index(virt)];

        if ((pde & (entry_present | entry_user)) != (entry_present | entry_user))
            return false;

        if ((pde & entry_huge) != 0)
            return true;

        const u64 pte = next_table(*this, virt, table_level::pt, pde)[pt_index(virt)];

        return (pte & (entry_present | entry_user)) == (entry_present | entry_user);
    }

    bool page_map::executable(vaddr_t virt) const {
        if (!user_accessible(virt))
            return false;

        const u64 pml4e = root_table(*this)[pml4_index(virt)];
        const u64 pdpe =
            next_table(*this, virt, table_level::pdpt, pml4e)[pdpt_index(virt)];

        if ((pdpe & entry_huge) != 0)
            return (pdpe & entry_no_execute) == 0;

        const u64 pde = next_table(*this, virt, table_level::pd, pdpe)[pd_index(virt)];

        if ((pde & entry_huge) != 0)
            return (pde & entry_no_execute) == 0;

        const u64 pte = next_table(*this, virt, table_level::pt, pde)[pt_index(virt)];

        return (pte & entry_no_execute) == 0;
    }

    // Host-side unit tests (tests/) compile this file directly, but they run
    // in user mode where `mov cr3` and `invlpg` are privileged. There they
    // record the root in the CPU-model slot instead, which is what the
    // recursive-window comparison reads back.
    void page_map::activate() const {
#ifdef ASTIA_HOST_TEST
        // Already running this root: writing it again would only model a
        // TLB flush that the hardware does not need either.
        if (host_active_roots[host_current_cpu] == _root)
            return;

        install_root(_root);
#else
        // A CR3 write flushes the non-global TLB entries, so a switch between
        // threads of one address space must not do it.  Reading CR3 back is
        // cheap and keeps the same-root check exact (PCID bits masked).
        if (installed_root() == _root)
            return;

        // Publish the new root only after the register holds it: a shootdown
        // aimed at this CPU must not skip it while it still caches the old
        // address space's user translations. Interrupts stay masked across
        // the register write and the publication so an IPI cannot observe a
        // half-done switch.
        interrupt_guard gate;

        install_root(_root);
#endif
    }

    page_map::edit_guard::edit_guard(page_map& map) {
        if (!map.valid())
            return;

        _previous_root = installed_root();
        if (_previous_root == 0)
            return;

        _lock = &map._lock;

        _lock->lock();

        _map = &map;

        if (_previous_root != map.root())
            install_root(map.root());
    }

    page_map::edit_guard::~edit_guard() {
        if (_map == nullptr)
            return;

        if (_previous_root != _map->root())
            install_root(_previous_root);

        _lock->unlock();
    }

    page_map::edit_guard page_map::edit() {
        return edit_guard(*this);
    }

    void page_map::invalidate(vaddr_t virt) {
#ifndef ASTIA_HOST_TEST
        asm volatile("invlpg (%0)" : : "r"(virt) : "memory");
#else
        (void) virt;
#endif
    }

#ifdef ASTIA_HOST_TEST
    void host_page_map_run_on_cpu(u32 cpu) {
        host_current_cpu = cpu < host_cpu_limit ? cpu : 0;
    }

    paddr_t host_page_map_installed_root() {
        return host_active_roots[host_current_cpu];
    }

    void host_page_map_reset() {
        for (usz cpu = 0; cpu < host_cpu_limit; ++cpu) {
            host_active_roots[cpu] = 0;
        }

        host_current_cpu = 0;
    }
#endif
} // namespace astia::arch
