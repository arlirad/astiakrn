#pragma once

#include <astia/common.hpp>

#include <astia/arch/x86/descriptor.hpp>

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

    constexpr u16 code_selector = x86::descriptor::kernel_code_selector;
    constexpr u16 data_selector = x86::descriptor::kernel_data_selector;

    /// Install the flat descriptor table and reload every segment register.
    void install();

    /// Base of the descriptor table currently installed.
    u32 base();

    /// Limit (bytes - 1) of the descriptor table currently installed.
    u16 limit();
} // namespace astia::arch::i686::gdt
