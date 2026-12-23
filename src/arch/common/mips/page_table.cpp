#include "page_table.hpp"

namespace astia::arch::mips {
    namespace {
        /// KSEG2 shares the index space with USEG and kernel TLB entries are
        /// global, so a kernel mapping installed there could also match a
        /// user access at the aliased USEG address (astiakrn#598).  The test
        /// uses the low 32 bits, so a genuine USEG address is never refused.
        bool kseg2_kernel_address(u64 address) {
            const u32 low = static_cast<u32>(address);

            return low >= 0xc0000000u && low < 0xe0000000u;
        }
    } // namespace

    u64* page_table::table(u64 physical) const {
        return static_cast<u64*>(direct_map(physical));
    }

    bool page_table::create(const page_allocator& allocator) {
        allocator_ = allocator;

        if (allocator_.allocate == nullptr)
            return false;

        root_ = allocator_.allocate(allocator_.context, root_pages);

        return root_ != 0;
    }

    const u64* page_table::level2(u64 virtual_address) const {
        if (root_ == 0 || !indexable(virtual_address))
            return nullptr;

        const u32 l1_index = static_cast<u32>(virtual_address >> level1_index_shift) &
                             (level1_entries - 1);
        const u64 l1_entry = table(root_)[l1_index];

        if ((l1_entry & pte_present) == 0)
            return nullptr;

        const u64 l2_physical = l1_entry & pte_physical_mask;

        return table(l2_physical);
    }

    u64* page_table::level2(u64 virtual_address, bool create_if_missing) {
        if (root_ == 0 || !indexable(virtual_address))
            return nullptr;

        auto* l1 = table(root_);

        const u32 l1_index = static_cast<u32>(virtual_address >> level1_index_shift) &
                             (level1_entries - 1);

        u64& l1_entry = l1[l1_index];

        if ((l1_entry & pte_present) != 0)
            return table(l1_entry & pte_physical_mask);

        if (!create_if_missing || allocator_.allocate == nullptr)
            return nullptr;

        const u64 l2_physical = allocator_.allocate(allocator_.context, 1);
        if (l2_physical == 0)
            return nullptr;

        l1_entry = l2_physical | pte_present;

        return table(l2_physical);
    }

    bool page_table::level2_empty(const u64* entries) const {
        for (u32 index = 0; index < level2_entries; ++index) {
            if ((entries[index] & pte_present) != 0)
                return false;
        }

        return true;
    }

    bool page_table::map_4k(u64 virtual_address, u64 physical_address, u64 flags) {
        if (!indexable(virtual_address) || kseg2_kernel_address(virtual_address))
            return false;

        if ((virtual_address & page_mask) != 0 || (physical_address & page_mask) != 0)
            return false;

        // Never truncate a physical address into the PTE field: that would
        // silently alias two frames.
        if ((physical_address >> pte_physical_bits) != 0)
            return false;

        u64* l2 = level2(virtual_address, true);
        if (l2 == nullptr)
            return false;

        const u32 index = static_cast<u32>(virtual_address >> level2_index_shift) &
                          (level2_entries - 1);

        // Replace any existing leaf: the page_map contract (map_4k) allows
        // remapping an address already present, as the other architectures
        // implement.  Callers that need to reject overlap check translate()
        // first (e.g. mapping_transaction).
        l2[index] = (physical_address & pte_physical_mask) | (flags & pte_flag_mask) |
                    pte_present;

        return true;
    }

    bool page_table::map_2m(u64 virtual_address, u64 physical_address, u64 flags) {
        if (!indexable(virtual_address) || kseg2_kernel_address(virtual_address))
            return false;

        constexpr u64 range = 2ull * 1024ull * 1024ull;

        if ((virtual_address & (range - 1)) != 0 || (physical_address & (range - 1)) != 0)
            return false;

        if ((physical_address >> pte_physical_bits) != 0 ||
            ((physical_address + range - 1) >> pte_physical_bits) != 0)
            return false;

        u64* l2 = level2(virtual_address, true);
        if (l2 == nullptr)
            return false;

        for (u32 index = 0; index < level2_entries; ++index) {
            if ((l2[index] & pte_present) != 0)
                return false;
        }

        for (u32 index = 0; index < level2_entries; ++index) {
            l2[index] = ((physical_address + static_cast<u64>(index) * page_size) &
                         pte_physical_mask) |
                        (flags & pte_flag_mask) | pte_present;
        }

        return true;
    }

    bool page_table::protect(u64 virtual_address, u64 flags) {
        if (!indexable(virtual_address))
            return false;

        auto* l2 = const_cast<u64*>(level2(virtual_address));
        if (l2 == nullptr)
            return false;

        const u32 index = static_cast<u32>(virtual_address >> level2_index_shift) &
                          (level2_entries - 1);

        if ((l2[index] & pte_present) == 0)
            return false;

        l2[index] =
            (l2[index] & pte_physical_mask) | (flags & pte_flag_mask) | pte_present;

        return true;
    }

    bool page_table::unmap(u64 virtual_address) {
        if (root_ == 0 || !indexable(virtual_address))
            return false;

        const u32 l1_index = static_cast<u32>(virtual_address >> level1_index_shift) &
                             (level1_entries - 1);

        u64& l1_entry = table(root_)[l1_index];

        if ((l1_entry & pte_present) == 0)
            return false;

        const u64 l2_physical = l1_entry & pte_physical_mask;

        auto* l2 = table(l2_physical);

        const u32 index = static_cast<u32>(virtual_address >> level2_index_shift) &
                          (level2_entries - 1);

        if ((l2[index] & pte_present) == 0)
            return false;

        l2[index] = 0;

        if (level2_empty(l2)) {
            l1_entry = 0;

            if (allocator_.release != nullptr)
                allocator_.release(allocator_.context, l2_physical, 1);
        }

        return true;
    }

    bool page_table::translate(u64 virtual_address, u64& physical_address,
                               u64& flags) const {
        if (!indexable(virtual_address))
            return false;

        const u64* l2 = level2(virtual_address);
        if (l2 == nullptr)
            return false;

        const u32 index = static_cast<u32>(virtual_address >> level2_index_shift) &
                          (level2_entries - 1);
        const u64 entry = l2[index];

        if ((entry & pte_present) == 0)
            return false;

        physical_address = (entry & pte_physical_mask) | (virtual_address & page_mask);
        flags            = entry & pte_flag_mask;

        return true;
    }
} // namespace astia::arch::mips
