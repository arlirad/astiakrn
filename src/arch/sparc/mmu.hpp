#pragma once

#include <astia/common.hpp>

// SPARC V8 Reference MMU (SRMMU) identity map for the sun4m stage.
//
// The SRMMU walks a context table, then three levels of page tables, and
// terminates in 4 KiB PTEs (hw/sparc/sun4m.c maps the reference MMU; the
// walk shape is documented in the SPARC V8 manual, chapter 6).  All tables
// live in .bss and are addressed by their physical identity addresses.
namespace astia::arch::sparc::mmu {
    inline constexpr u32 page_size = 4096;

    /// Build an identity map covering `ram_limit` bytes of RAM and the
    /// device window [`device_base`, `device_limit`) and enable the MMU.
    /// RAM is cacheable, the device window is uncached.  Returns false when
    /// the ranges exceed the static table capacity or are not page aligned.
    bool enable_identity(u32 ram_limit, u32 device_base, u32 device_limit);

    /// Read the SRMMU control register, for the post-enable diagnostic.
    u32 read_control();

    /// Read the SRMMU context register.
    u32 read_context();

    /// Read the fault status register (clears it on the reference MMU).
    u32 read_fault_status();

    /// Read the fault address register.
    u32 read_fault_address();

    /// Context table installed by enable_identity().  The generic page map
    /// shares it: the SRMMU has one context table and switches address
    /// spaces through the context register.
    u32* kernel_context_table();

    /// Context number the identity map runs in.
    u32 kernel_context();

    /// Level-0 table of the identity map.
    u32* kernel_level0();
} // namespace astia::arch::sparc::mmu
