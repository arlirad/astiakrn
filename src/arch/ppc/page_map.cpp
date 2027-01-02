#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "cpu.hpp"
#include "tlb.hpp"

// ppc32 page_map over the e500 MMU.
//
// Two translation databases back this map:
//   - TLB1: 16 fully-associative entries for large supervisor windows. Early
//     boot owns the initial identity windows; page-table frames are accessed
//     later through a temporary 4 KiB TLB1 window.
//   - TLB0: 4-way set-associative 4 KiB entries tagged by PID.  Every user
//     mapping (page_flags::user) is recorded in a software two-level page
//     table owned by this map and installed in TLB0 lazily by the IVOR13/14
//     refill path.  Each map owns one PID; activate() programs PID0 and
//     flushes TLB0 when the active map changes, so a process can only
//     resolve its own entries.
//
// The software table is a plain two-level array: 1024 level-1 entries (one
// per 4 MiB) pointing at 1024-entry second-level tables of 4 KiB PTEs.  Both
// levels come from the kernel frame allocator and are accessed through the
// temporary TLB window.
namespace astia::arch {
    namespace {
        page_map kernel_map_storage{};
        paddr_t  next_root = 1;
        u32      next_pid  = 1;

        constexpr u32 table_entries = 1024;

        // Software PTE: physical page number in bits 12-31, flags below.
        constexpr u32 pte_present  = 1u << 0;
        constexpr u32 pte_writable = 1u << 1;
        constexpr u32 pte_user     = 1u << 2;
        constexpr u32 pte_exec     = 1u << 3;
        constexpr u32 pte_device   = 1u << 4;
        constexpr u32 pte_page     = 0xfffff000u;

        /// Address space the CPU currently runs under.  One CPU in this port,
        /// so one pointer; activate() flushes TLB0 whenever it changes.
        page_map* active_map = nullptr;

        /// PIDs are 8-bit on e500 and 0 means global.  Reuse after wrap is
        /// safe because activating a different map flushes TLB0.
        u32 allocate_pid() {
            const u32 value = next_pid;

            next_pid = value >= 0xffu ? 1u : value + 1u;

            return value;
        }

        u32 pte_from_flags(page_flags flags) {
            if (!has_flag(flags, page_flags::present))
                return 0;

            u32 value = pte_present;

            if (has_flag(flags, page_flags::writable))
                value |= pte_writable;

            if (has_flag(flags, page_flags::user))
                value |= pte_user;

            if (!has_flag(flags, page_flags::no_execute))
                value |= pte_exec;

            if (has_flag(flags, page_flags::device))
                value |= pte_device;

            return value;
        }

        constexpr vaddr_t table_access_address = 0xf0000000u;

        /// Slot of `virt` in a two-level table, or nullptr when absent.
        u32* pte_slot(u32* root, vaddr_t virt) {
            if (root == nullptr)
                return nullptr;

            const u32 first = root[(virt >> 22) & (table_entries - 1)];

            if ((first & pte_present) == 0)
                return nullptr;

            auto* second =
                static_cast<u32*>(physical_frame_access(first & pte_page));

            return &second[(virt >> 12) & (table_entries - 1)];
        }
    } // namespace

    void* physical_frame_access(paddr_t physical) {
        ppc::tlb::mapping current{};

        if (ppc::tlb::lookup(table_access_address, current)) {
            if (!ppc::tlb::remap(table_access_address, physical))
                return nullptr;
        }
        else if (!ppc::tlb::map(
                     {table_access_address, physical, 4096, false, true, false, true,
                      false})) {
            return nullptr;
        }

        return reinterpret_cast<void*>(static_cast<usz>(table_access_address));
    }

    void enable_physical_frame_access() {}

    page_map::~page_map() {
        if (_table == 0)
            return;

        auto* root = static_cast<u32*>(physical_frame_access(_table));

        for (u32 index = 0; index < table_entries; ++index) {
            if ((root[index] & pte_present) != 0)
                mm::kernel_frames().release(root[index] & pte_page, 1);
        }

        mm::kernel_frames().release(_table, 1);

        _table = 0;
    }

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent), _first_child(other._first_child),
          _next_sibling(other._next_sibling), _pid(other._pid), _table(other._table) {
        other._root         = 0;
        other._parent       = nullptr;
        other._first_child  = nullptr;
        other._next_sibling = nullptr;
        other._pid          = 0;
        other._table        = 0;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this == &other)
            return *this;

        unlink_from_parent();

        _root         = other._root;
        _parent       = other._parent;
        _first_child  = other._first_child;
        _next_sibling = other._next_sibling;
        _pid          = other._pid;
        _table        = other._table;

        other._root         = 0;
        other._parent       = nullptr;
        other._first_child  = nullptr;
        other._next_sibling = nullptr;
        other._pid          = 0;
        other._table        = 0;

        return *this;
    }

    page_map page_map::create(const page_map* parent) {
        // The id names the map; translations live in TLB1 and the per-map
        // software table.  Kernel windows are shared through the parent link.
        const paddr_t root = next_root++;
        page_map      result{root, parent};

        // PID 0 is the global/kernel id; user spaces start at 1.
        result._pid = parent == nullptr ? 0 : allocate_pid();

        return result;
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz count, page_flags flags) {
        return detail::map_pages(*this, virt, phys, count, flags);
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        constexpr u64 page_size = 4096;

        if ((virt & (page_size - 1)) != 0 || (phys & (page_size - 1)) != 0)
            return false;

        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing)) {
            // Already covered: succeed only if the window translates this
            // address to the requested frame.
            return existing.physical + (virt - existing.effective) == phys;
        }

        const bool device = has_flag(flags, page_flags::device);
        const bool user   = has_flag(flags, page_flags::user);
        const bool write  = has_flag(flags, page_flags::writable);
        const bool exec   = !has_flag(flags, page_flags::no_execute);

        if (user) {
            // User mappings live in this map's software table and are
            // installed in TLB0 with this map's PID on demand.
            if (phys > 0xfffff000ull)
                return false;

            core::spinlock_guard guard(_lock);

            auto* root = _table == 0
                             ? nullptr
                             : static_cast<u32*>(physical_frame_access(_table));

            if (root == nullptr) {
                const u64 frame = mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

                if (frame == mm::allocator::invalid_frame)
                    return false;

                _table = frame;
                 root   = static_cast<u32*>(physical_frame_access(frame));
            }

            const u32 first_index = (virt >> 22) & (table_entries - 1);

            if ((root[first_index] & pte_present) == 0) {
                const u64 frame = mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

                if (frame == mm::allocator::invalid_frame)
                    return false;

                // Publish only a fully initialized table.
                root[first_index] = static_cast<u32>(frame) | pte_present;
            }

            auto* second = static_cast<u32*>(
                physical_frame_access(root[first_index] & pte_page));

            u32& pte = second[(virt >> 12) & (table_entries - 1)];

            const u32 entry = static_cast<u32>(phys) | pte_from_flags(flags);

            // A cached TLB0 entry carries the old translation and
            // permissions; retargeting or reprotecting the PTE must drop it
            // or the CPU keeps writing through the stale (e.g. writable
            // copy-on-write) entry.
            if (pte != entry) {
                ppc::tlb::flush_tlb0();

                pte = entry;
            }

            return true;
        }

        // Large-page promotion: a window that translates every address to
        // itself can never alias another owner, so over-mapping it is safe
        // and collapses a page-by-page direct map into a few TLB1 entries.
        // A non-identity request only proves one page, so it never promotes.
        if (virt == phys) {
            ppc::tlb::mapping promoted{};

            if (ppc::tlb::promote(virt, phys, device, true, promoted))
                return true;
        }

        return ppc::tlb::map({virt, phys, page_size, device, true, user, write, exec});
    }

    bool page_map::map_large_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        constexpr u64 block_size  = 2 * 1024 * 1024;
        constexpr u64 window_size = 4 * 1024 * 1024;

        if ((virt & (block_size - 1)) != 0 || (phys & (block_size - 1)) != 0)
            return false;

        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing))
            return existing.physical + (virt - existing.effective) == phys;

        const bool device = has_flag(flags, page_flags::device);
        const bool user   = has_flag(flags, page_flags::user);
        const bool write  = has_flag(flags, page_flags::writable);
        const bool exec   = !has_flag(flags, page_flags::no_execute);

        // User mappings are 4 KiB in TLB0; a 2 MiB user request is not part
        // of the port's ABI.
        if (user)
            return false;

        // TLB1 sizes are powers of four, so a 2 MiB request can only be
        // honoured by a larger aligned window that covers it.
        if (virt == phys) {
            ppc::tlb::mapping promoted{};

            if (ppc::tlb::promote(virt, phys, device, true, promoted))
                return true;
        }

        if ((virt & (window_size - 1)) != 0 || (phys & (window_size - 1)) != 0)
            return false;

        return ppc::tlb::map({virt, phys, window_size, device, true, user, write, exec});
    }

    bool page_map::unmap(vaddr_t virt) {
        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing)) {
            // Only an exact window can be removed; a page inside a larger
            // TLB1 entry would need splitting.
            if (existing.effective != virt)
                return false;

            return ppc::tlb::unmap(virt);
        }

        core::spinlock_guard guard(_lock);

        auto* root = _table == 0 ? nullptr
                                  : static_cast<u32*>(physical_frame_access(_table));
        u32*  pte  = pte_slot(root, virt);

        if (pte == nullptr || (*pte & pte_present) == 0)
            return false;

        *pte = 0;

        ppc::tlb::flush_tlb0();

        return true;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing)) {
            const bool user  = has_flag(flags, page_flags::user);
            const bool write = has_flag(flags, page_flags::writable);
            const bool exec  = !has_flag(flags, page_flags::no_execute);

            // Per-page protection is a MAS3 rewrite, which only an exact
            // 4 KiB window can carry; a page inside a larger identity window
            // keeps the window's permissions.
            if (existing.effective == virt && existing.size == 4096)
                return ppc::tlb::reprotect(virt, user, write, exec);

            return !user || existing.user;
        }

        core::spinlock_guard guard(_lock);

        auto* root = _table == 0 ? nullptr
                                  : static_cast<u32*>(physical_frame_access(_table));
        u32*  pte  = pte_slot(root, virt);

        if (pte == nullptr || (*pte & pte_present) == 0)
            return false;

        *pte = (*pte & pte_page) | pte_from_flags(flags);

        ppc::tlb::flush_tlb0();

        return true;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing))
            return existing.physical + (virt - existing.effective);

        auto*      root = _table == 0 ? nullptr
                                       : static_cast<u32*>(physical_frame_access(_table));
        const u32* pte  = pte_slot(root, virt);

        if (pte != nullptr && (*pte & pte_present) != 0)
            return *pte & pte_page;

        if (_parent != nullptr)
            return _parent->translate(virt);

        return invalid;
    }

    bool page_map::writable(vaddr_t virt) const {
        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing))
            return !existing.device && (!existing.user || existing.user_write);

        auto*      root = _table == 0 ? nullptr
                                       : static_cast<u32*>(physical_frame_access(_table));
        const u32* pte  = pte_slot(root, virt);

        if (pte != nullptr && (*pte & pte_present) != 0)
            return (*pte & pte_writable) != 0;

        return _parent != nullptr && _parent->writable(virt);
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing))
            return existing.user;

        auto*      root = _table == 0 ? nullptr
                                       : static_cast<u32*>(physical_frame_access(_table));
        const u32* pte  = pte_slot(root, virt);

        if (pte != nullptr && (*pte & pte_present) != 0)
            return (*pte & pte_user) != 0;

        return _parent != nullptr && _parent->user_accessible(virt);
    }

    bool page_map::executable(vaddr_t virt) const {
        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing))
            return !existing.device && (!existing.user || existing.user_exec);

        auto*      root = _table == 0 ? nullptr
                                       : static_cast<u32*>(physical_frame_access(_table));
        const u32* pte  = pte_slot(root, virt);

        if (pte != nullptr && (*pte & pte_present) != 0)
            return (*pte & pte_exec) != 0;

        return _parent != nullptr && _parent->executable(virt);
    }

    void page_map::activate() const {
        if (_root == 0)
            return;

        if (active_map != this) {
            ppc::tlb::set_pid(_pid);
            ppc::tlb::flush_tlb0();

            active_map = const_cast<page_map*>(this);
        }

        ppc::tlb::synchronize();
    }

    void page_map::invalidate(vaddr_t virt) {
        (void) virt;

        // A precise invalidate needs the entry index; flushing TLB0 is the
        // conservative equivalent until that is worth the MAS search.
        if (active_map != nullptr)
            ppc::tlb::flush_tlb0();

        asm volatile("isync" : : : "memory");
    }

    /// IVOR13/14 refill: install a TLB0 entry for a miss on the active map
    /// when its software table records the page.  Runs in exception context
    /// (MSR[EE]=0, one CPU), so it reads the table without the map lock: the
    /// table publishes entries in an order that makes a concurrent insert
    /// either invisible or complete, and entries are only removed after the
    /// PTE is cleared.
    bool page_map_refill(vaddr_t virt, bool instruction, bool write) {
        page_map* map = active_map;
        if (map == nullptr)
            return false;

        // DEAR/SRR0 carry the exact faulting address; the TLB entry covers
        // its page.
        virt &= ~static_cast<vaddr_t>(0xfffull);

        const paddr_t phys = map->translate(virt);

        if (phys == page_map::invalid || !map->user_accessible(virt))
            return false;

        if ((instruction && !map->executable(virt)) || (write && !map->writable(virt)))
            return false;

        return ppc::tlb::map_page(virt, phys, map->address_space_id(), true,
                                  map->writable(virt), map->executable(virt), false);
    }

    void page_map::unlink_from_parent() {
        if (_parent == nullptr)
            return;

        auto*      parent = const_cast<page_map*>(_parent);
        page_map** link   = &parent->_first_child;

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
        (void) source;
    }

    // #530: there is nothing to publish on ppc32.  Kernel mappings are
    // supervisor TLB1 windows, and TLB1 entries carry no PID/TID (MAS1[TID]
    // stays 0), so every address space - including a child created before the
    // window existed - resolves them in hardware.  The per-map software table
    // only ever records user mappings (the TLB0, PID-tagged half), and those
    // are never inherited.  Hence no map or unmap path calls
    // publish_kernel_entry(), and no slot is shared with a parent or child.
    void page_map::publish_kernel_entry(usz slot, u64 entry) {
        (void) slot;
        (void) entry;
    }

    void page_map::publish_kernel_entry_locked(usz slot, u64 entry) {
        (void) slot;
        (void) entry;
    }

    bool page_map::slot_is_shared(usz) const {
        return false;
    }

    core::spinlock& page_map::table_lock(usz) {
        // No slot is shared, so the per-map lock always suffices; the global
        // kernel-slot lock of the shared contract has no ppc32 counterpart.
        return _lock;
    }

    page_map* kernel_page_map() {
        static bool initialized = false;
        if (!initialized) {
            kernel_map_storage = page_map::create();
            initialized        = true;
        }

        return &kernel_map_storage;
    }
} // namespace astia::arch
