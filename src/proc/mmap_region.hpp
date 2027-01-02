#pragma once

#include <astia/common.hpp>
#include <astia/fs.hpp>
#include <astia/mm/address_space.hpp>
#include <astia/mm/kernel_mapping.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::proc {
    struct shared_futex_mapping {
        mm::phys_region*                    backing = nullptr;
        mm::shptr<mm::phys_region_identity> identity;
        mm::kernel_mapping                  mapping;
        u32*                                word   = nullptr;
        usz                                 page   = 0;
        usz                                 offset = 0;

        void release() {
            mm::phys_region* region = backing;

            backing  = nullptr;
            identity = {};
            word     = nullptr;

            mapping.release();

            if (region != nullptr)
                region->release_range(page, 1);

            page   = 0;
            offset = 0;
        }
    };

    enum class map_protection : u32 {
        none  = 0,
        read  = 1u << 0,
        write = 1u << 1,
        exec  = 1u << 2
    };

    enum class map_flags : u32 {
        none      = 0,
        shared    = 0x01,
        priv      = 0x02,
        fixed     = 0x10,
        anonymous = 0x20,
        noreserve = 0x4000,
        stack     = 0x20000
    };

    inline constexpr u32 valid_map_protection_bits =
        static_cast<u32>(map_protection::read) | static_cast<u32>(map_protection::write) |
        static_cast<u32>(map_protection::exec);
    inline constexpr u32 valid_map_flag_bits =
        static_cast<u32>(map_flags::shared) | static_cast<u32>(map_flags::priv) |
        static_cast<u32>(map_flags::fixed) | static_cast<u32>(map_flags::anonymous) |
        static_cast<u32>(map_flags::noreserve) | static_cast<u32>(map_flags::stack);
    constexpr map_protection operator|(map_protection a, map_protection b) {
        return static_cast<map_protection>(static_cast<u32>(a) | static_cast<u32>(b));
    }
    constexpr map_protection operator&(map_protection a, map_protection b) {
        return static_cast<map_protection>(static_cast<u32>(a) & static_cast<u32>(b));
    }
    constexpr map_flags operator|(map_flags a, map_flags b) {
        return static_cast<map_flags>(static_cast<u32>(a) | static_cast<u32>(b));
    }
    constexpr map_flags operator&(map_flags a, map_flags b) {
        return static_cast<map_flags>(static_cast<u32>(a) & static_cast<u32>(b));
    }

    constexpr bool has(map_protection v, map_protection f) {
        return (v & f) != map_protection::none;
    }

    constexpr bool has(map_flags v, map_flags f) {
        return (v & f) != map_flags::none;
    }

    /// Whether a mapping may ever gain write access.  Private mappings
    /// copy-on-write their backing and shared anonymous mappings have no
    /// file; a shared file mapping is writable only when the open file
    /// description retained at map time was opened for writing.  This is
    /// the permission mprotect must not launder from a read-only
    /// descriptor (POSIX: EACCES).
    inline bool mapping_may_write(bool shared, const fs::open_file* file) {
        if (!shared || file == nullptr)
            return true;

        return fs::open_file_writable(file->flags());
    }

    /// PROT_* word to PTE flags: user and present always; writable when
    /// PROT_WRITE; executable only when PROT_EXEC (x86 defaults to NX).
    /// The arch translates these into its native bits.
    constexpr mm::mapping_flags pte_flags(map_protection prot) {
        auto flags = mm::mapping_flags::present;

        if (prot != map_protection::none)
            flags = flags | mm::mapping_flags::user;

        if (has(prot, map_protection::write))
            flags = flags | mm::mapping_flags::writable;

        if (!has(prot, map_protection::exec))
            flags = flags | mm::mapping_flags::no_execute;

        return flags;
    }

    /// One contiguous user virtual range and the phys_region backing
    /// it.  An address space keeps these base-sorted; a Copy-on-Write
    /// fault will split one into neighbours (as Linux splits VMAs), so
    /// every entry names exactly one backing region and no page
    /// straddles two of them.
    ///
    /// `holds_ref` marks which entry carries the address space's
    /// reference on the backing: a split shares it, and a removal
    /// hands it to a surviving neighbour (the siblings of a split are
    /// adjacent in the list) so the frames die exactly when the last
    /// mapping of this address space does.
    ///
    /// `file`/`file_offset` give a private file mapping its identity:
    /// the open file description is kept alive by this entry, so the
    /// mapping survives close(), and the offset records where the
    /// range was captured from.  Null/0 for anonymous mappings.
    struct mmap_region {
        mmap_region*   next   = nullptr;
        u64            base   = 0; ///< page-aligned
        usz            pages  = 0;
        map_protection prot   = map_protection::none;
        bool           shared = false;
        /// Whether this mapping may ever gain write access, decided once
        /// at map time from the retained file description's access mode.
        /// protect() consults it before installing writable PTEs.
        bool may_write = false;
        // A reserved mapping is in the VMA list only to claim its address
        // range.  It is not visible to lookup/fault/pin until page tables
        // have been installed and the transaction publishes it.
        bool pending = false;
        /// A pending node that munmap is tearing down.  It keeps its range
        /// reserved while the page tables are removed in bounded batches.
        bool unloading = false;
        /// The unmap call that owns this teardown.  The page-table pass and
        /// the final detach only touch their own nodes: a concurrent unmap
        /// must not steal another call's reservation mid-teardown and leave
        /// its pages mapped.
        u32  unload_owner = 0;
        bool stack        = false;
        /// A lazy region whose untouched pages fault in zeroed on first
        /// access; kept on the VMA so clones inherit the same behaviour.
        bool demand_zero = false;
        /// The range past the end of the mapped file.  Its address space is
        /// reserved, no PTE is installed, and an access faults with SIGBUS
        /// instead of materialising a zero page.
        bool             beyond_eof   = false;
        usz              mapped_pages = 0;
        bool             holds_ref    = false;
        mm::phys_region* backing      = nullptr;
        /// First page in `backing` represented by this VMA.  This is
        /// non-zero when an unmap trims the front of a region or when
        /// a shared file mapping starts at a page offset.
        usz                      region_page = 0;
        mm::shptr<fs::open_file> file;
        u64                      file_offset = 0;

        u64 size() const {
            return pages * mm::phys_region::frame_size;
        }

        u64 end() const {
            return base + size();
        }

        bool covers(u64 addr) const {
            return addr >= base && addr < end();
        }
    };
} // namespace astia::proc
