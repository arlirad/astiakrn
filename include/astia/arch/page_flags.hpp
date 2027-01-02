#pragma once

#include <astia/common.hpp>

// Mapping attributes, kept in their own header so arch code that only needs
// the flag vocabulary (for example the shared x86 page-entry bits) does not
// pull in the whole page_map address-space API and its locking dependencies.
// This matters on freestanding 32-bit targets, where the libc++ headers
// behind <astia/atomic.hpp> have no thread API to select.

namespace astia::arch {
    /// Attributes for a mapping. The values are abstract (arch-neutral);
    /// each arch translates them into its hardware page-table entry bits.
    enum class page_flags : u64 {
        none          = 0,
        present       = 1ull << 0,
        writable      = 1ull << 1,
        user          = 1ull << 2,
        write_through = 1ull << 3,
        cache_disable = 1ull << 4,
        global        = 1ull << 5,
        no_execute    = 1ull << 6,
        /// Selects the backend's Device memory policy for MMIO. The arch
        /// backend decides the exact MAIR/descriptor encoding and forces
        /// Device mappings non-executable; x86_64 treats this as a no-op.
        device = 1ull << 7,
        /// Selects write-combining normal memory where the backend supports
        /// it. x86_64 encodes this as the PAT bit with PCD/PWT clear, which
        /// requires IA32_PAT entry 4 to be programmed as WC.
        write_combining = 1ull << 8,
        /// Prefer a backend large-page mapping when the requested range and
        /// alignment permit it. Backends may fall back to base pages.
        large = 1ull << 9,
        /// The mapping is owned by the current physical window lease. The
        /// backend may keep TLB invalidation local while the lease is held.
        local = 1ull << 10,
    };

    constexpr page_flags operator|(page_flags a, page_flags b) {
        return static_cast<page_flags>(static_cast<u64>(a) | static_cast<u64>(b));
    }

    constexpr bool has_flag(page_flags value, page_flags bit) {
        return (static_cast<u64>(value) & static_cast<u64>(bit)) != 0;
    }
} // namespace astia::arch
