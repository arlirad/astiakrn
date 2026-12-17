#include "board.hpp"
#include "sun4i_intc.hpp"

namespace astia::plat::sun4i::intc {
    namespace {
        // Register map (A10 User Manual, "Interrupt Controller"):
        //   0x00 vector, 0x04 base address, 0x08 protection, 0x0c NMI.
        //   Each bank group is three words: pending 0x10, FIQ pending
        //   0x20, enable 0x40, mask 0x50.
        constexpr u32 vector_register = 0x00;
        constexpr u32 pending_base    = 0x10;
        constexpr u32 enable_base     = 0x40;
        constexpr u32 mask_base       = 0x50;

        volatile u32* register_at(u32 offset) {
            return reinterpret_cast<volatile u32*>(intc_base + offset);
        }

        u32 bank_of(u32 irq) {
            return irq / 32u;
        }

        u32 bit_of(u32 irq) {
            return 1u << (irq % 32u);
        }
    } // namespace

    void initialize() {
        for (u32 bank = 0; bank < banks; ++bank) {
            *register_at(enable_base + bank * 4u) = 0;
            *register_at(mask_base + bank * 4u)   = 0xffffffffu;
        }
    }

    void enable(u32 irq) {
        if (irq / 32u >= banks)
            return;

        const u32 bank = bank_of(irq);
        const u32 bit  = bit_of(irq);

        auto* enable = register_at(enable_base + bank * 4u);

        *enable |= bit;

        auto* mask = register_at(mask_base + bank * 4u);

        *mask &= ~bit;
    }

    void disable(u32 irq) {
        if (irq / 32u >= banks)
            return;

        const u32 bank = bank_of(irq);
        const u32 bit  = bit_of(irq);

        *register_at(mask_base + bank * 4u) |= bit;
    }

    u32 acknowledge() {
        const u32 vector = *register_at(vector_register);

        // The vector register holds the acknowledged source's address
        // offset (IRQ number * 4); zero means no source is pending.
        return vector == 0 ? spurious : vector / 4u;
    }

    u32 pending(u32 bank) {
        return bank < banks ? *register_at(pending_base + bank * 4u) : 0;
    }

    u32 enabled(u32 bank) {
        return bank < banks ? *register_at(enable_base + bank * 4u) : 0;
    }

    u32 masked(u32 bank) {
        return bank < banks ? *register_at(mask_base + bank * 4u) : 0;
    }

    void end(u32 irq) {
        (void) irq;

        // Pending is level-derived on the A10: the handler clears the
        // device's status bit and the line deasserts.
    }
} // namespace astia::plat::sun4i::intc
