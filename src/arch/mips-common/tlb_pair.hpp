#pragma once

#include <astia/common.hpp>

// Shared TLB entry bookkeeping for the MIPS ports.  A MIPS TLB entry covers an
// even/odd 4 KiB page pair; the pair allocator owns the indices at or above
// Wired and keeps both halves coherent with the software page table.
namespace astia::arch::mips {
    struct tlb_entry {
        u64  virtual_page  = 0; ///< VPN2, 8 KiB aligned.
        u32  asid          = 0;
        u64  even_physical = 0;
        u64  odd_physical  = 0;
        bool even_valid    = false;
        bool odd_valid     = false;
        u32  cache         = 3; ///< 3 = cached write-back.
        u32  page_mask     = 0; ///< 0 = 4 KiB pages.
    };

    /// Hardware access the allocator needs, implemented per port on top of its
    /// CP0 helpers.
    struct tlb_backend {
        u32 entry_count                                       = 0;
        bool (*probe)(u64 virtual_page, u32 asid, u32& index) = nullptr;
        tlb_entry (*read)(u32 index)                          = nullptr;
        void (*install)(u32 index, const tlb_entry& value)    = nullptr;
    };

    class tlb_pair_allocator {
        public:
        static constexpr u32 max_entries = 64;

        /// `wired` entries stay reserved for the kernel.
        bool initialize(const tlb_backend& backend, u32 wired);

        /// Map one 4 KiB page, preserving the other half of its pair.
        bool map_4k(u64 virtual_address, u64 physical_address, u32 asid);

        /// Remove one 4 KiB page.  An emptied pair is invalidated and freed.
        bool unmap_4k(u64 virtual_address, u32 asid);

        /// Drop every non-wired entry owned by `asid`.
        void purge_asid(u32 asid);

        /// Drop every non-wired entry.
        void purge_all();

        [[nodiscard]] u32 entry_count() const {
            return backend_.entry_count;
        }

        [[nodiscard]] u32 wired() const {
            return wired_;
        }

        private:
        [[nodiscard]] u32 allocate_index();
        void              free_index(u32 index);
        void              invalidate(u32 index);
        void              purge_index(u32 index);

        tlb_backend backend_{};
        u32         wired_       = 0;
        u64         used_        = 0;
        u32         next_victim_ = 0;
    };
} // namespace astia::arch::mips
