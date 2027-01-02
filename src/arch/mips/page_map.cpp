#include <astia/arch/layout.hpp>
#include <astia/arch/mips/cp0.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "asid.hpp"
#include "cpu.hpp"
#include "page_table.hpp"

// MIPS32 TLB-backed page_map on the shared common/mips software page table.
//
// The kernel runs in the unmapped KSEG0/KSEG1 windows, so kernel addresses
// need no TLB entry: translate() answers them directly.  Everything else (the
// KSEG2 heap window today, USEG user pages in M2b) is described by the shared
// two-level page table and installed lazily by the refill handler.
// EntryHi.ASID selects the address space; ASID 0 belongs to the kernel map.

namespace astia::arch {
    namespace {
        using namespace astia::arch::mips;

        constexpr u64 kseg0_start = 0x80000000ull;
        constexpr u64 kseg1_start = 0xa0000000ull;
        constexpr u64 kseg_window = 0x20000000ull;
        constexpr u64 direct_mask = kseg_window - 1;

        constexpr u64 even_odd_span = 2ull * mips::page_size;
        constexpr u64 even_odd_mask = even_odd_span - 1;

        constexpr usz max_maps = 32;

        struct map_entry {
            page_table table{};
            u32        asid        = 0;
            map_entry* parent      = nullptr;
            u64        root_frame  = 0;
            u32        root_frames = 0;
            bool       used        = false;
        };

        map_entry      map_entries[max_maps];
        asid_allocator asids;
        map_entry*     kernel_map_entry = nullptr;

        /// True for the fixed unmapped windows: KSEG0 and KSEG1.
        bool direct_mapped(u64 address) {
            return address >= kseg0_start && address < kseg1_start + kseg_window;
        }

        u64 direct_physical(u64 address) {
            return address & direct_mask;
        }

        map_entry* entry_of(paddr_t root) {
            for (map_entry& entry : map_entries) {
                if (entry.used && entry.table.root() == root)
                    return &entry;
            }

            return nullptr;
        }

        map_entry* free_entry() {
            for (map_entry& entry : map_entries) {
                if (!entry.used) {
                    entry      = map_entry{};
                    entry.used = true;

                    return &entry;
                }
            }

            return nullptr;
        }

        /// The shared L1 is 1024 entries = 8 KiB, so the root allocation is
        /// two contiguous frames; every later allocation (L2 tables) is one.
        u64 allocate_frame(void* context, u32 pages) {
            if (!astia::mm::kernel_frames().initialized())
                return 0;

            auto* entry = static_cast<map_entry*>(context);

            if (entry != nullptr && entry->root_frames == 0 &&
                pages == mips::root_pages) {
                const u64 frames = astia::mm::kernel_frames().alloc(
                    pages, astia::mm::frame_flags::zeroed);

                if (frames == astia::mm::allocator::invalid_frame)
                    return 0;

                entry->root_frame  = frames;
                entry->root_frames = pages;

                return frames;
            }

            return astia::mm::kernel_frames().alloc(pages,
                                                    astia::mm::frame_flags::zeroed);
        }

        void release_frame(void* context, u64 physical, u32 pages) {
            if (physical == 0 || !astia::mm::kernel_frames().initialized())
                return;

            auto* entry = static_cast<map_entry*>(context);

            if (entry != nullptr && entry->root_frame == physical &&
                entry->root_frames != 0) {
                astia::mm::kernel_frames().release(physical, pages);

                entry->root_frame  = 0;
                entry->root_frames = 0;

                return;
            }

            astia::mm::kernel_frames().release(physical, pages);
        }

        u32 tlb_entry_count() {
            const u32 config1 = cp0::read_config1();

            return ((config1 & cp0::config1_mmu_size_mask) >>
                    cp0::config1_mmu_size_shift) +
                   1;
        }

        u32 to_entry_lo(u64 physical, u64 flags) {
            u32 value = static_cast<u32>((physical >> 12) << cp0::entry_lo_pfn_shift);

            value &= cp0::entry_lo_pfn_mask;
            value |= (flags & pte_device) ? cp0::entry_lo_cache_uncached
                                          : cp0::entry_lo_cache_cached;

            if ((flags & pte_writable) != 0)
                value |= cp0::entry_lo_dirty;

            // RI/XI are the Release 3 protection bits; XI is honoured only
            // when PageGrain.XIE is set, so set the TLB bit only when the
            // enable actually stuck (it is enabled at boot).
            if ((flags & pte_no_execute) != 0 &&
                (cp0::read_page_grain() & cp0::page_grain_xie) != 0)
                value |= cp0::entry_lo_xi;

            value |= cp0::entry_lo_valid;

            if ((flags & pte_user) == 0)
                value |= cp0::entry_lo_global;

            return value;
        }

        u64 to_pte_flags(page_flags flags) {
            u64 value = 0;

            if (has_flag(flags, page_flags::present))
                value |= pte_present;

            if (has_flag(flags, page_flags::writable))
                value |= pte_writable;

            if (has_flag(flags, page_flags::user))
                value |= pte_user;

            if (has_flag(flags, page_flags::device))
                value |= pte_device;

            if (has_flag(flags, page_flags::no_execute))
                value |= pte_no_execute;

            return value;
        }

        void purge_all() {
            // TLBR/TLBWI manipulate EntryHi, which carries the ASID of the
            // address space currently running: leave it as found.
            const u32 saved_entry_hi = cp0::read_entry_hi();
            const u32 wired          = mips::cpu::read_wired();
            const u32 count          = tlb_entry_count();

            for (u32 index = wired; index < count; ++index) {
                mips::cpu::write_index(index);
                cp0::write_entry_hi(0u);
                cp0::write_entry_lo0(0u);
                cp0::write_entry_lo1(0u);
                cp0::tlb_write_indexed();
            }

            cp0::write_entry_hi(saved_entry_hi);
            mips::cpu::ehb();
        }

        void purge_asid(u32 asid) {
            // TLBR loads EntryHi from the selected TLB entry.  EntryHi.ASID is
            // the CPU's notion of the current address space, so a purge of
            // another (dying) space must not leave a stale ASID behind: the
            // next refill for the live space would resolve through it.
            const u32 saved_entry_hi = cp0::read_entry_hi();
            const u32 wired          = mips::cpu::read_wired();
            const u32 count          = tlb_entry_count();

            for (u32 index = wired; index < count; ++index) {
                mips::cpu::write_index(index);
                cp0::tlb_read();

                if ((cp0::read_entry_hi() & cp0::entry_hi_asid_mask) != asid)
                    continue;

                cp0::write_entry_lo0(0u);
                cp0::write_entry_lo1(0u);
                cp0::tlb_write_indexed();
            }

            cp0::write_entry_hi(saved_entry_hi);
            mips::cpu::ehb();
        }

        void invalidate_page(u64 address, u32 asid) {
            // TLBP needs EntryHi set to the target, but EntryHi.ASID is the
            // running address space: restore it before returning.
            const u32 saved_entry_hi = cp0::read_entry_hi();

            cp0::write_entry_hi(static_cast<u32>(address & ~(mips::page_size - 1)) |
                                (asid & cp0::entry_hi_asid_mask));
            cp0::tlb_probe();
            mips::cpu::ehb();

            const u32 index = mips::cpu::read_index();

            if ((index & cp0::index_probe_failure) != 0) {
                cp0::write_entry_hi(saved_entry_hi);
                mips::cpu::ehb();

                return;
            }

            cp0::write_entry_lo0(0u);
            cp0::write_entry_lo1(0u);
            cp0::tlb_write_indexed();
            cp0::write_entry_hi(saved_entry_hi);
            mips::cpu::ehb();
        }

        void release_root(map_entry& entry) {
            purge_asid(entry.asid);

            if (entry.asid != 0)
                asids.release(entry.asid);

            if (entry.root_frames != 0)
                release_frame(&entry, entry.root_frame, entry.root_frames);
            else
                release_frame(nullptr, entry.table.root(), 1);

            entry = map_entry{};
        }
    } // namespace

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent) {
        other._root   = 0;
        other._parent = nullptr;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this != &other) {
            if (valid()) {
                if (map_entry* entry = entry_of(_root))
                    release_root(*entry);
            }

            _root         = other._root;
            _parent       = other._parent;
            other._root   = 0;
            other._parent = nullptr;
        }

        return *this;
    }

    page_map::~page_map() {
        if (valid()) {
            if (map_entry* entry = entry_of(_root))
                release_root(*entry);
        }
    }

    page_map page_map::create(const page_map* parent) {
        map_entry* entry = free_entry();
        if (entry == nullptr)
            return page_map{};

        if (!entry->table.create(page_allocator{entry, allocate_frame, release_frame})) {
            entry->used = false;

            return page_map{};
        }

        entry->parent = parent != nullptr ? entry_of(parent->root()) : nullptr;

        u32 asid = asids.allocate(entry);

        if (asid == 0) {
            // Every ASID is in use: drop the TLB state and start over.
            purge_all();
            asids.reset();

            asid = asids.allocate(entry);
        }

        if (asid == 0) {
            release_frame(nullptr, entry->table.root(), mips::root_pages);

            entry->used = false;

            return page_map{};
        }

        entry->asid = asid;

        return page_map(entry->table.root(), parent);
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz count, page_flags flags) {
        return detail::map_pages(*this, virt, phys, count, flags);
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (direct_mapped(virt))
            return phys == direct_physical(virt);

        map_entry* entry = entry_of(_root);
        if (entry == nullptr)
            return false;

        // A remap replaces the leaf in place, so a stale TLB entry for the
        // old frame or old protection must be dropped.
        u64        previous_physical = 0;
        u64        previous_flags    = 0;
        const bool replacing =
            entry->table.translate(virt, previous_physical, previous_flags);

        const bool mapped = entry->table.map_4k(virt, phys, to_pte_flags(flags));

        if (mapped && replacing)
            invalidate_page(virt, entry->asid);

        if (!mapped)
            astia::log::context<"arch">::child<"mips">::error(
                "base page map failed virt=%llx phys=%llx root=%llx",
                static_cast<unsigned long long>(virt),
                static_cast<unsigned long long>(phys),
                static_cast<unsigned long long>(entry->table.root()));

        return mapped;
    }

    bool page_map::map_large_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (direct_mapped(virt))
            return phys == direct_physical(virt);

        map_entry* entry = entry_of(_root);
        if (entry == nullptr)
            return false;

        return entry->table.map_2m(virt, phys, to_pte_flags(flags));
    }

    bool page_map::unmap(vaddr_t virt) {
        if (direct_mapped(virt))
            return false;

        map_entry* entry = entry_of(_root);

        if (entry == nullptr || !entry->table.unmap(virt))
            return false;

        invalidate_page(virt, entry->asid);

        return true;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        map_entry* entry = entry_of(_root);
        if (entry == nullptr)
            return false;

        // Update the PTE in place: no unmap/remap window that could leave the
        // page unmapped when an allocation fails.  page_table::protect also
        // tolerates an unaligned virt, which the base page helper rejects.
        if (!entry->table.protect(virt, to_pte_flags(flags)))
            return false;

        // The software table is the authority: drop the stale TLB entry so the
        // next access refills with the new permissions.
        invalidate_page(virt, entry->asid);

        return true;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        if (direct_mapped(virt))
            return direct_physical(virt);

        if (map_entry* entry = entry_of(_root)) {
            u64 physical = 0;
            u64 flags    = 0;

            if (entry->table.translate(virt, physical, flags))
                return physical;
        }

        if (_parent != nullptr)
            return _parent->translate(virt);

        return invalid;
    }

    bool page_map::writable(vaddr_t virt) const {
        if (direct_mapped(virt))
            return true;

        if (map_entry* entry = entry_of(_root)) {
            u64 physical = 0;
            u64 flags    = 0;

            if (entry->table.translate(virt, physical, flags))
                return (flags & pte_writable) != 0;
        }

        return _parent != nullptr && _parent->writable(virt);
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        if (direct_mapped(virt))
            return false;

        if (map_entry* entry = entry_of(_root)) {
            u64 physical = 0;
            u64 flags    = 0;

            if (entry->table.translate(virt, physical, flags))
                return (flags & pte_user) != 0;
        }

        return _parent != nullptr && _parent->user_accessible(virt);
    }

    bool page_map::executable(vaddr_t virt) const {
        if (direct_mapped(virt))
            return true;

        if (map_entry* entry = entry_of(_root)) {
            u64 physical = 0;
            u64 flags    = 0;

            if (entry->table.translate(virt, physical, flags))
                return (flags & pte_device) == 0;
        }

        return _parent != nullptr && _parent->executable(virt);
    }

    void page_map::activate() const {
        map_entry* entry = entry_of(_root);

        const u32 asid = entry != nullptr ? entry->asid : 0;

        cp0::write_entry_hi((cp0::read_entry_hi() & ~cp0::entry_hi_asid_mask) | asid);
        mips::cpu::ehb();
    }

    void page_map::invalidate(vaddr_t virt) {
        invalidate_page(virt, cp0::read_entry_hi() & cp0::entry_hi_asid_mask);
    }

    page_map* kernel_page_map() {
        static map_entry* entry = nullptr;
        static page_map   map{};

        // The frame allocator may not exist when the first caller asks for the
        // kernel map; retry until it does.
        if (!map.valid() && astia::mm::kernel_frames().initialized()) {
            page_map created = page_map::create();

            if (created.valid()) {
                entry            = entry_of(created.root());
                kernel_map_entry = entry;
                map              = static_cast<page_map&&>(created);
            }
        }

        return &map;
    }
} // namespace astia::arch

namespace astia::arch::mips {
    /// Install the TLB entry for a refill fault.  The vector stub sets
    /// Status.EXL and reuses the general frame, so the full interrupted
    /// context is already saved when this runs.
    bool handle_tlb_refill(u32 fault_address) {
        using namespace astia::arch;

        const u32 entry_hi = cp0::read_entry_hi();
        const u32 asid     = entry_hi & cp0::entry_hi_asid_mask;

        map_entry* entry = nullptr;

        // KSEG2 is kernel-only.  Resolve it in the kernel map regardless of
        // the ASID still held in EntryHi from the interrupted context: the
        // 1024-entry L1 index aliases KSEG2 with high USEG addresses, so
        // walking the user table first would find the wrong PTE.
        if (fault_address >= kseg2_start || asid == 0)
            entry = kernel_map_entry;
        else
            entry = static_cast<map_entry*>(asids.owner(asid));

        const u64 pair_base = fault_address & ~even_odd_mask;

        while (entry != nullptr) {
            u64 even_physical = 0;
            u64 even_flags    = 0;
            u64 odd_physical  = 0;
            u64 odd_flags     = 0;

            const bool even =
                entry->table.translate(pair_base, even_physical, even_flags);
            const bool odd = entry->table.translate(pair_base + mips::page_size,
                                                    odd_physical, odd_flags);

            // Only the faulting half must be present: installing an entry
            // with V=0 for the accessed half would retry the refill forever.
            const bool fault_odd = ((fault_address >> mips::page_shift) & 1u) != 0;

            if (fault_odd ? odd : even) {
                const u64 fault_flags = fault_odd ? odd_flags : even_flags;

                // A fetch from a no_execute page is a protection fault, not a
                // missing translation: reinstalling the same entry would
                // livelock.  A fetch is identified by EPC == badvaddr (a data
                // fault has the faulting instruction in EPC); a fetch in a
                // branch delay slot reports the branch in EPC with BD set, so
                // EPC + 4 is checked too.  The heuristic can misread a data
                // access whose address equals EPC - vanishingly unlikely.
                const u32 epc   = mips::cpu::read_epc();
                const u32 cause = mips::cpu::read_cause();

                const bool fetch =
                    epc == fault_address ||
                    ((cause & cp0::cause_bd) != 0 && epc + 4u == fault_address);

                if (fetch && (fault_flags & pte_no_execute) != 0 &&
                    (cp0::read_page_grain() & cp0::page_grain_xie) != 0)
                    return false;

                const u32 lo0 = even ? to_entry_lo(even_physical, even_flags) : 0u;
                const u32 lo1 = odd ? to_entry_lo(odd_physical, odd_flags) : 0u;

                cp0::write_page_mask(0u);
                cp0::write_entry_hi(static_cast<u32>(pair_base) | asid);
                cp0::write_entry_lo0(lo0);
                cp0::write_entry_lo1(lo1);
                cp0::tlb_write_random();
                mips::cpu::ehb();

                return true;
            }

            entry = entry->parent;
        }

        return false;
    }
} // namespace astia::arch::mips
