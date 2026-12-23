#pragma once

#include <astia/common.hpp>

// SPARC V8 is a 32-bit address space (ILP32).  The kernel identity-maps low
// RAM and the on-board I/O window at 0x71000000, so user mappings are kept
// below the device window; the top of the space is kernel/device territory.
namespace astia::arch::sparc {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 32;

        // Above the kernel heap window (32 MiB..64 MiB) so a static userspace
        // image cannot land on kernel pages.
        inline static constexpr u64 image_base    = 0x40000000ull;
        inline static constexpr u64 address_limit = 0x70000000ull;
        // Ascending: process TLS arena < mmap < dynamic images < TLS payload
        // < main stack < address limit.  src/dl/dl.cpp hands the range
        // [mmap_top, tls_base) to its allocator, so mmap_top must stay below
        // tls_base (astiakrn#1274).  The stack sits above the TLS payload: a
        // literal swap of mmap_top and tls_base would have put the stack
        // inside the dynamic-image range and the TLS payload on top of it.
        inline static constexpr u64 mmap_top           = 0x6e000000ull;
        inline static constexpr u64 tls_base           = 0x6f700000ull;
        inline static constexpr u64 stack_top          = 0x6fff0000ull;
        inline static constexpr u64 process_tls_first  = 0x6d000000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0x60000000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        static_assert(mmap_top < tls_base,
                      "the dynamic-image window [mmap_top, tls_base) is inverted");
        static_assert(process_tls_first < mmap_top,
                      "the process TLS slots must stay below the mmap ceiling");
        static_assert(tls_base + (8 * 1024 * 1024) <= stack_top,
                      "the main stack must stay clear of the TLS payload");

        // A register-window overflow handler spills the interrupted window at
        // its %sp with traps disabled, so it cannot take a page fault on a
        // lazily absent stack page.  The user stack is the spill area and has
        // to be resident before the thread runs.
        inline static constexpr bool stack_must_be_resident = true;

        static constexpr bool is_canonical(u64 address) {
            return address < (u64{1} << virtual_address_bits);
        }
    };
} // namespace astia::arch::sparc
