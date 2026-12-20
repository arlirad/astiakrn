#include "plic.hpp"

#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

namespace astia::arch::riscv32::plic {
    namespace {
        constexpr u32 priority_base    = 0x000000;
        constexpr u32 enable_base      = 0x002000;
        constexpr u32 enable_stride    = 0x80;
        constexpr u32 context_base     = 0x200000;
        constexpr u32 context_stride   = 0x1000;
        constexpr u32 threshold_offset = 0;
        constexpr u32 claim_offset     = 4;

        constexpr u32 source_priority = 1;

        [[nodiscard]] volatile u32* word(u32 base, u32 offset) {
            return reinterpret_cast<volatile u32*>(static_cast<usz>(base + offset));
        }
    } // namespace

    namespace {
        u32 route_base  = 0;
        u32 route_harts = 0;

        // Serialises the enable-word read-modify-write: two harts routing
        // different lines into the same word would otherwise lose one.
        astia::core::spinlock route_lock;
    } // namespace

    void set_route(u32 base, u32 hart_count) {
        route_base  = base;
        route_harts = hart_count;
    }

    void set_route_harts(u32 hart_count) {
        route_harts = hart_count < max_harts ? hart_count : max_harts;
    }

    bool route_irq(u32 irq) {
        // Source 0 is not a valid PLIC source, and a missing route would
        // silently leave a registered handler undeliverable.
        if (route_base == 0 || route_harts == 0 || irq == 0)
            return false;

        set_priority(route_base, irq, source_priority);

        for (u32 hart = 0; hart < route_harts; ++hart) {
            enable(route_base, context_for_hart(hart), irq);
        }

        return true;
    }

    void set_priority(u32 base, u32 irq, u32 priority) {
        *word(base, priority_base + irq * 4) = priority;
    }

    void enable(u32 base, u32 context, u32 irq) {
        astia::arch::interrupt_spinlock_guard guard(route_lock);

        volatile u32* enable_word =
            word(base, enable_base + context * enable_stride + (irq / 32) * 4);

        *enable_word = *enable_word | (1u << (irq % 32));
    }

    void set_threshold(u32 base, u32 context, u32 threshold) {
        *word(base, context_base + context * context_stride + threshold_offset) =
            threshold;
    }

    u32 claim(u32 base, u32 context) {
        return *word(base, context_base + context * context_stride + claim_offset);
    }

    void complete(u32 base, u32 context, u32 irq) {
        *word(base, context_base + context * context_stride + claim_offset) = irq;
    }

    void initialize(u32 base, u32 context) {
        set_priority(base, uart_irq, source_priority);
        enable(base, context, uart_irq);
        set_threshold(base, context, 0);
    }
} // namespace astia::arch::riscv32::plic
