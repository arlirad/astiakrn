#pragma once

#include <astia/common.hpp>

#include "page_table.hpp"
#include "tlb_pair.hpp"

// The kernel's own TLB-backed window for mappings that cannot use the KSEG0
// direct map (the generic heap).  The software page table is authoritative;
// the TLB is filled on demand by the refill handler, so the window size is not
// limited by the number of TLB entries.
namespace astia::arch::mips {
    bool kernel_tlb_initialize(const page_allocator& allocator,
                               const tlb_backend&    backend);
    bool kernel_tlb_ready();

    /// Software-map one 4 KiB kernel page and try to install its (global) TLB
    /// entry now.  A full TLB is fine: refill installs it on first touch.
    bool kernel_tlb_map(u64 virtual_address, u64 physical_address, u64 flags);

    /// Remove one page from the software table and the TLB.
    bool kernel_tlb_unmap(u64 virtual_address);

    /// Software translate; false when unmapped.
    bool kernel_tlb_translate(u64 virtual_address, u64& physical_address);

    /// Resolve `virtual_address` and install its TLB entry.  Called from the
    /// refill handler; false when the address is not mapped.
    bool kernel_tlb_refill(u64 virtual_address);
} // namespace astia::arch::mips
