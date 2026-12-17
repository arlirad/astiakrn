#pragma once

#include <astia/arch/x86/descriptor.hpp>
#include <astia/common.hpp>

// The flat 32-bit GDT for the early stage: a null entry, one ring-0 code
// segment, and one ring-0 data segment, each spanning the whole 4 GiB
// address space.  Mirrors the x86_64 port's descriptor layout with 32-bit
// (non-long-mode) code/data attributes.

namespace astia::arch::i686::gdt {
    struct [[gnu::packed]] pointer {
        u16 limit;
        u32 base;
    };

    static_assert(sizeof(pointer) == 6);

    constexpr u16 code_selector      = x86::descriptor::kernel_code_selector;
    constexpr u16 data_selector      = x86::descriptor::kernel_data_selector;
    constexpr u16 user_data_selector = 0x1B; // ring-3 data  (0x18 + RPL 3)
    constexpr u16 user_code_selector = 0x23; // ring-3 code  (0x20 + RPL 3)
    constexpr u16 tss_selector       = 0x28;
    // Ring-3 TLS descriptor (GDT entry 6).  In 32-bit protected mode the
    // segment base comes from this descriptor, not the IA32_GS_BASE MSR
    // (that one only applies in long mode).
    constexpr u16 user_tls_selector = 0x33;

    /// Install the descriptor table (ring-0 pair, ring-3 pair, TSS) and
    /// reload every segment register plus the task register.
    void install();

    /// Ring-0 stack the CPU switches to on a ring-3 interrupt (TSS esp0).
    void set_kernel_stack(u32 stack_top);

    /// Point the ring-3 TLS descriptor (loaded in %gs) at `base`.
    void set_user_tls(u32 base);

    /// Base of the descriptor table currently installed.
    u32 base();

    /// Limit (bytes - 1) of the descriptor table currently installed.
    u16 limit();
} // namespace astia::arch::i686::gdt
