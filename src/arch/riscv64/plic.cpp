#include "plic.hpp"

namespace astia::arch::riscv64::plic {
    namespace {
        constexpr u64 priority_base    = 0x000000;
        constexpr u64 enable_base      = 0x002000;
        constexpr u64 enable_stride    = 0x80;
        constexpr u64 context_base     = 0x200000;
        constexpr u64 context_stride   = 0x1000;
        constexpr u64 threshold_offset = 0;
        constexpr u64 claim_offset     = 4;

        constexpr u32 source_priority = 1;

        [[nodiscard]] volatile u32* word(u64 base, u64 offset) {
            return reinterpret_cast<volatile u32*>(base + offset);
        }
    } // namespace

    void set_priority(u64 base, u32 irq, u32 priority) {
        *word(base, priority_base + static_cast<u64>(irq) * 4) = priority;
    }

    void enable(u64 base, u32 context, u32 irq) {
        volatile u32* enable_word =
            word(base, enable_base + static_cast<u64>(context) * enable_stride +
                           static_cast<u64>(irq / 32) * 4);

        *enable_word = *enable_word | (1u << (irq % 32));
    }

    void disable(u64 base, u32 context, u32 irq) {
        volatile u32* enable_word =
            word(base, enable_base + static_cast<u64>(context) * enable_stride +
                           static_cast<u64>(irq / 32) * 4);

        *enable_word = *enable_word & ~(1u << (irq % 32));
    }

    void set_threshold(u64 base, u32 context, u32 threshold) {
        *word(base, context_base + static_cast<u64>(context) * context_stride +
                        threshold_offset) = threshold;
    }

    u32 claim(u64 base, u32 context) {
        return *word(base, context_base + static_cast<u64>(context) * context_stride +
                               claim_offset);
    }

    void complete(u64 base, u32 context, u32 irq) {
        *word(base, context_base + static_cast<u64>(context) * context_stride +
                        claim_offset) = irq;
    }

    void initialize(u64 base, u32 context) {
        set_priority(base, uart_irq, source_priority);
        enable(base, context, uart_irq);
        set_threshold(base, context, 0);
    }
} // namespace astia::arch::riscv64::plic
