#include "interrupts.hpp"

#include <astia/arch/x86/descriptor.hpp>

namespace astia::arch::i686::interrupts {
    namespace {
        struct [[gnu::packed]] idt_entry {
            u16 offset_low;
            u16 selector;
            u8  zero;
            u8  type_attr;
            u16 offset_high;
        };

        static_assert(sizeof(idt_entry) == 8);

        struct [[gnu::packed]] idt_pointer {
            u16 limit;
            u32 base;
        };

        static_assert(sizeof(idt_pointer) == 6);

        extern "C" const u32 isr_stub_table[256];

        constexpr u16 kernel_code_selector = x86::descriptor::kernel_code_selector;
        // Present, ring 0, 32-bit interrupt gate (IF cleared on entry).
        constexpr u8 gate_type_attr = x86::descriptor::gate_32_interrupt;

        alignas(8) idt_entry entries[256]{};
        idt_pointer          descriptor{};
    } // namespace

    bool install() {
        for (u32 vector = 0; vector < 256; ++vector) {
            const u32 stub = isr_stub_table[vector];

            entries[vector].offset_low  = static_cast<u16>(stub & 0xFFFFu);
            entries[vector].selector    = kernel_code_selector;
            entries[vector].zero        = 0;
            entries[vector].type_attr   = gate_type_attr;
            entries[vector].offset_high = static_cast<u16>(stub >> 16);
        }

        descriptor.limit = sizeof(entries) - 1;
        descriptor.base  = reinterpret_cast<u32>(entries);

        asm volatile("lidt %0" : : "m"(descriptor) : "memory");

        return true;
    }

    u32 idt_base() {
        return descriptor.base;
    }

    u16 idt_limit() {
        return descriptor.limit;
    }
} // namespace astia::arch::i686::interrupts
