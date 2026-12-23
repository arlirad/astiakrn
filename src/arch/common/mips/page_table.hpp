#pragma once

#include <astia/common.hpp>

// Two-level software page table shared by the MIPS ports.  Pages are 4 KiB.
//
//   L1 (1024 entries) indexes VA[30:21] and holds L2 table pointers.
//   L2 (512 entries)  indexes VA[20:12] and holds the PTEs.
//
// This covers the 2 GiB MIPS user segment (USEG).  The index uses only
// VA[30:12], which is deliberate: the kernel map also serves KSEG2 addresses
// (the direct-window heap) through the same table, so the 32-bit compatible
// aliasing is a documented property, not an accident.  The tables live in physical
// memory and are accessed through the KSEG0 direct map, so the walker never
// needs a TLB entry of its own - the same property the refill handler relies
// on.  The hardware TLB entry is built from a PTE by the per-arch page_map.
namespace astia::arch::mips {
#if defined(ASTIA_HOST_TEST)
    // Host tests own their memory: the direct map is the identity and a
    // physical address is just the host pointer.
    inline constexpr u64 kseg0_base        = 0;
    inline constexpr u32 pte_physical_bits = 63;
#elif defined(__mips64)
    inline constexpr u64 kseg0_base        = 0xffffffff80000000ull;
    inline constexpr u32 pte_physical_bits = 36;
#else
    inline constexpr u64 kseg0_base        = 0x80000000ull;
    inline constexpr u32 pte_physical_bits = 32;
#endif

    inline constexpr u32 page_shift = 12;
    inline constexpr u64 page_size  = 1ull << page_shift;
    inline constexpr u64 page_mask  = page_size - 1;

    inline constexpr u32 level1_index_shift = 21;
    inline constexpr u32 level2_index_shift = 12;
    inline constexpr u32 level1_entries     = 1024;
    inline constexpr u32 level2_entries     = 512;

    /// Software PTE flags (not the hardware EntryLo encoding).
    inline constexpr u64 pte_present    = 1ull << 0;
    inline constexpr u64 pte_writable   = 1ull << 1;
    inline constexpr u64 pte_user       = 1ull << 2;
    inline constexpr u64 pte_device     = 1ull << 3;
    inline constexpr u64 pte_no_execute = 1ull << 4;
    inline constexpr u64 pte_flag_mask  = 0xfffull;
    inline constexpr u64 pte_physical_mask =
        ((1ull << pte_physical_bits) - 1) & ~page_mask;

    /// KSEG0 view of a physical address.
    inline void* direct_map(u64 physical) {
        return reinterpret_cast<void*>(kseg0_base + physical);
    }

    /// The windows the software table may be indexed with.  The walk uses
    /// only VA[30:12], so a wider address silently aliases a USEG slot:
    /// VA + 2 GiB and VA + 4 GiB resolve to the same PTE.  Accepted are
    /// 32-bit MIPS64 addresses (zero- or sign-extended, as KSEG requires)
    /// inside the 2 GiB USEG window or the KSEG2 window the port deliberately
    /// shares with it (astiakrn#598); KSEG0/KSEG1 are direct-mapped and KSEG3
    /// is not used, so they have no business in this table.
    inline constexpr u32 useg_limit  = 0x80000000u;
    inline constexpr u32 kseg2_start = 0xc0000000u;
    inline constexpr u32 kseg2_end   = 0xe0000000u;

    inline bool indexable(u64 virtual_address) {
        const u32 high = static_cast<u32>(virtual_address >> 32);
        const u32 low  = static_cast<u32>(virtual_address);

        if (high != 0 && high != 0xffffffffu)
            return false;

        return low < useg_limit || (low >= kseg2_start && low < kseg2_end);
    }

    /// True for the KSEG2 window in either the zero- or sign-extended 32-bit
    /// form.  The window shares the table's index space with USEG by design
    /// (astiakrn#598): callers that must not install kernel TLB aliases use
    /// this to refuse it, while translate/unmap still resolve it.
    inline bool kseg2_kernel_address(u64 address) {
        const u32 low = static_cast<u32>(address);

        return low >= kseg2_start && low < kseg2_end;
    }

    /// True when a TLB entry built from these software PTE flags can complete
    /// the access.  A store additionally needs EntryLo.D, which the MIPS
    /// ports only set from pte_writable: a valid-but-clean entry makes the
    /// retried store raise TLB modify instead of making progress, so the
    /// refill must decline to install it and let the fault be repaired (CoW)
    /// first.
    inline bool pte_allows_access(u64 flags, bool write) {
        if ((flags & pte_present) == 0)
            return false;

        return !write || (flags & pte_writable) != 0;
    }

    /// The root table is two 4 KiB frames (1024 entries), level-2 tables are
    /// one, so the allocator works in contiguous page runs.
    inline constexpr u32 root_pages = 2;

    struct page_allocator {
        void* context                                           = nullptr;
        u64 (*allocate)(void* context, u32 pages)               = nullptr;
        void (*release)(void* context, u64 physical, u32 pages) = nullptr;
    };

    class page_table {
        public:
        page_table() = default;

        /// Allocate the root table.  The allocator must return zeroed,
        /// 4 KiB-aligned physical pages (or 0 on failure).
        bool create(const page_allocator& allocator);

        /// Map one 4 KiB page.
        bool map_4k(u64 virtual_address, u64 physical_address, u64 flags);

        /// Map a 2 MiB range as 512 consecutive 4 KiB PTEs.  Fails when any
        /// PTE in the range is already present.
        bool map_2m(u64 virtual_address, u64 physical_address, u64 flags);

        /// Remove one 4 KiB page.  Emptied L2 tables are returned.
        bool unmap(u64 virtual_address);

        /// Replace the software flags of one mapped page, keeping its
        /// physical address.  It never allocates, so it cannot fail
        /// half-way (unlike unmap + map).
        bool protect(u64 virtual_address, u64 flags);

        /// Software walk.  Returns false when the page is not mapped.
        bool translate(u64 virtual_address, u64& physical_address, u64& flags) const;

        /// Physical address of the root table, 0 before create().
        [[nodiscard]] u64 root() const {
            return root_;
        }

        private:
        [[nodiscard]] u64*       table(u64 physical) const;
        [[nodiscard]] u64*       level2(u64 virtual_address, bool create_if_missing);
        [[nodiscard]] const u64* level2(u64 virtual_address) const;
        [[nodiscard]] bool       level2_empty(const u64* entries) const;

        u64            root_ = 0;
        page_allocator allocator_{};
    };
} // namespace astia::arch::mips
