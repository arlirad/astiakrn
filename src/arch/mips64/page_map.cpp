#include <astia/arch/layout.hpp>
#include <astia/arch/mips/cp0.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "asid.hpp"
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
        constexpr u64 kseg2_start = 0xc0000000ull;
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

        /// True for the fixed unmapped windows: KSEG0 and KSEG1.  MIPS64
        /// requires KSEG addresses to be sign-extended, so classify by the low
        /// 32 bits - both the zero- and the sign-extended form mean the same
        /// segment.
        bool direct_mapped(u64 address) {
            const u32 low = static_cast<u32>(address);

            return low >= kseg0_start && low < kseg1_start + kseg_window;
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

        // Debug guard: the same physical frame must never back two virtual
        // pages.  A double allocation aliases them and silently corrupts the
        // heap metadata (the frame allocator has no such check of its own).
        constexpr u32 tracked_limit_bytes = 0x10000000;
        constexpr u32 tracked_frames      = tracked_limit_bytes / 4096;
        u64           tracked_bitmap[tracked_frames / 64];

        void track_frame(u64 frame) {
            const u32 index = static_cast<u32>(frame / 4096);
            if (index >= tracked_frames)
                return;

            const u64 bit = 1ull << (index % 64);

            if ((tracked_bitmap[index / 64] & bit) != 0) {
                astia::log::context<"arch">::child<"mips">::error(
                    "frame 0x%llx handed out twice",
                    static_cast<unsigned long long>(frame));

                while (true) {
                    __asm__ volatile("wait");
                }
            }

            tracked_bitmap[index / 64] |= bit;
        }

        /// The shared L1 is 1024 entries = 8 KiB, so the root allocation is
        /// two contiguous frames; every later allocation (L2 tables) is one.
        u64 allocate_frame(void* context, u32 pages) {
            if (!astia::mm::kernel_frames().initialized())
                return 0;

            auto* entry = static_cast<map_entry*>(context);

            u64 frames = 0;

            if (entry != nullptr && entry->root_frames == 0 &&
                pages == mips::root_pages) {
                frames = astia::mm::kernel_frames().alloc(pages,
                                                          astia::mm::frame_flags::zeroed);

                if (frames == astia::mm::allocator::invalid_frame)
                    return 0;

                entry->root_frame  = frames;
                entry->root_frames = pages;
            }
            else {
                frames = astia::mm::kernel_frames().alloc(pages,
                                                          astia::mm::frame_flags::zeroed);
            }

            if (frames == astia::mm::allocator::invalid_frame)
                return 0;

            for (u32 page = 0; page < pages; ++page) {
                track_frame(frames + static_cast<u64>(page) * 4096);
            }

            return frames;
        }

        void release_frame(void* context, u64 physical, u32 pages) {
            if (physical == 0 || !astia::mm::kernel_frames().initialized())
                return;

            // A released frame may be handed out again: clear its tracking
            // bits or the next allocation reports a false double use.
            for (u32 page = 0; page < pages; ++page) {
                const u32 index = static_cast<u32>((physical + page * 4096) / 4096);
                if (index < tracked_frames)
                    tracked_bitmap[index / 64] &= ~(1ull << (index % 64));
            }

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

        u64 to_entry_lo(u64 physical, u64 flags) {
            u64 value = (physical >> 12) << cp0::entry_lo_pfn_shift;

            value &= cp0::entry_lo_pfn_mask;
            value |= (flags & pte_device) ? cp0::entry_lo_cache_uncached
                                          : cp0::entry_lo_cache_cached;

            if ((flags & pte_writable) != 0)
                value |= cp0::entry_lo_dirty;

            // XI is at bit 62 in the 64-bit EntryLo register view; the CPU
            // honours it only when PageGrain.XIE is set.  Without the enable
            // the port is W^X-less - the boot path reports that once, and
            // this refill path must not log (it runs under the address-space
            // lock and may not touch the heap or page map).
            if ((flags & pte_no_execute) != 0 &&
                (cp0::read_page_grain() & cp0::page_grain_xie) != 0)
                value |= cp0::entry_lo_xi64;

            // Validity follows the PTE: a PROT_NONE reservation must not
            // become a user-accessible mapping.  A fault on such a page is
            // then a genuine fault for the signal path, not a silent grant.
            if ((flags & pte_present) != 0)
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
            const u64 saved_hi = cp0::read_entry_hi();
            const u32 wired    = cp0::read_wired();
            const u32 count    = tlb_entry_count();

            for (u32 index = wired; index < count; ++index) {
                cp0::write_index(index);
                cp0::write_entry_hi(0u);
                cp0::write_entry_lo0(0u);
                cp0::write_entry_lo1(0u);
                cp0::tlb_write_indexed();
            }

            cp0::write_entry_hi(saved_hi);
            cp0::ehb();
        }

        void purge_asid(u32 asid) {
            // tlb_read overwrites EntryHi with each entry's VPN2/ASID: put the
            // caller's back or the next user refill walks the wrong map.
            const u64 saved_hi = cp0::read_entry_hi();
            const u32 wired    = cp0::read_wired();
            const u32 count    = tlb_entry_count();

            for (u32 index = wired; index < count; ++index) {
                cp0::write_index(index);
                cp0::tlb_read();

                if ((cp0::read_entry_hi() & cp0::entry_hi_asid_mask) != asid)
                    continue;

                cp0::write_entry_lo0(0u);
                cp0::write_entry_lo1(0u);
                cp0::tlb_write_indexed();
            }

            cp0::write_entry_hi(saved_hi);
            cp0::ehb();
        }

        void invalidate_page(u64 address, u32 asid) {
            const u64 saved_hi = cp0::read_entry_hi();

            // Keep the full (sign-extended) VPN2: truncating to 32 bits makes
            // tlbp miss every KSEG2 entry installed by the refill.
            cp0::write_entry_hi((address & ~static_cast<u64>(mips::page_size - 1)) |
                                static_cast<u64>(asid & cp0::entry_hi_asid_mask));
            cp0::tlb_probe();
            cp0::ehb();

            const u32 index = cp0::read_index();

            if ((index & cp0::index_probe_failure) != 0) {
                cp0::write_entry_hi(saved_hi);

                return;
            }

            cp0::write_entry_lo0(0u);
            cp0::write_entry_lo1(0u);
            cp0::tlb_write_indexed();
            cp0::write_entry_hi(saved_hi);
            cp0::ehb();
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

    namespace {
        /// True when `address` would be translated through the TLB in the
        /// KSEG2 window.  KSEG2 shares the page-table index with USEG, and
        /// kernel TLB entries are global, so a global entry installed there
        /// would also match a user access at the aliased USEG address
        /// (astiakrn#598).  The port keeps every kernel mapping in the KSEG0
        /// direct window instead.
        bool kseg2_kernel_address(u64 address) {
            const u32 low = static_cast<u32>(address);

            return low >= 0xc0000000u && low < 0xe0000000u;
        }
    } // namespace

    bool page_map::map_4k(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (direct_mapped(virt))
            return phys == direct_physical(virt);

        if (kseg2_kernel_address(virt))
            return false; // no kernel TLB mappings in the KSEG2 alias window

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
                "map_4k failed virt=%llx phys=%llx root=%llx",
                static_cast<unsigned long long>(virt),
                static_cast<unsigned long long>(phys),
                static_cast<unsigned long long>(entry->table.root()));

        return mapped;
    }

    bool page_map::map_2m(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (direct_mapped(virt))
            return phys == direct_physical(virt);

        if (kseg2_kernel_address(virt))
            return false; // no kernel TLB mappings in the KSEG2 alias window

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

    bool page_map::protect_4k(vaddr_t virt, page_flags flags) {
        map_entry* entry = entry_of(_root);
        if (entry == nullptr)
            return false;

        // Update the PTE in place: no unmap/remap window that could leave the
        // page unmapped when an allocation fails.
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
        cp0::ehb();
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
    /// context is already saved when this runs.  `write` is the faulting
    /// access kind: a store must not be handed a clean (EntryLo.D=0) entry.
    bool handle_tlb_refill(u64 fault_address, bool write) {
        using namespace astia::arch;

        // A fetch from a no_execute page is a protection fault, not a
        // missing translation: reinstalling the same entry would livelock.
        // A fetch is identified by EPC == badvaddr (a data fault has the
        // faulting instruction in EPC and the data address in badvaddr).
        u64 epc = 0;

        __asm__ volatile("mfc0 %0, $14" : "=r"(epc));

        const bool fetch = !write && epc == fault_address;

        const u64 entry_hi  = cp0::read_entry_hi();
        const u32 asid      = static_cast<u32>(entry_hi & cp0::entry_hi_asid_mask);
        const u32 address32 = static_cast<u32>(fault_address);

        map_entry* entry = nullptr;

        // KSEG2 is kernel-only.  Resolve it in the kernel map regardless of
        // the ASID still held in EntryHi from the interrupted context: the
        // 1024-entry L1 index aliases KSEG2 with high USEG addresses, so
        // walking the user table first would find the wrong PTE.
        const bool user_fault = address32 < kseg2_start && asid != 0;

        if (!user_fault)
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

                // A store needs EntryLo.D, or the retry raises TLB modify
                // and re-enters this refill: a livelock.  A read-only PTE is
                // either copy-on-write (the process layer can break it) or a
                // genuine protection fault (the signal path must see it), so
                // decline instead of installing a clean entry.
                if (!pte_allows_access(fault_flags, write))
                    return false;

                if (fetch && (fault_flags & pte_no_execute) != 0 &&
                    (cp0::read_page_grain() & cp0::page_grain_xie) != 0)
                    return false;

                const u64 lo0 = even ? to_entry_lo(even_physical, even_flags) : 0u;
                const u64 lo1 = odd ? to_entry_lo(odd_physical, odd_flags) : 0u;

                cp0::write_page_mask(0u);
                cp0::write_entry_hi(pair_base | asid);
                cp0::write_entry_lo0(lo0);
                cp0::write_entry_lo1(lo1);
                cp0::tlb_write_random();
                cp0::ehb();

                return true;
            }

            // A user fault must never resolve through the kernel map: the
            // L1 index aliases USEG with KSEG2, so a parent walk could install
            // a kernel PTE for a user address.
            entry = user_fault ? nullptr : entry->parent;
        }

        return false;
    }
} // namespace astia::arch::mips
