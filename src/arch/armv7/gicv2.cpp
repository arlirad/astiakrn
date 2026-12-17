#include "gicv2.hpp"

namespace astia::arch::armv7::gicv2 {
    namespace {
        constexpr u32 distributor_control  = 0x000;
        constexpr u32 distributor_group    = 0x080;
        constexpr u32 distributor_enable   = 0x100;
        constexpr u32 distributor_target   = 0x800;
        constexpr u32 distributor_priority = 0x400;

        constexpr u32 cpu_control      = 0x0000;
        constexpr u32 cpu_priority     = 0x0004;
        constexpr u32 cpu_binary_point = 0x0008;
        constexpr u32 cpu_acknowledge  = 0x000c;
        constexpr u32 cpu_end          = 0x0010;

        constexpr u32 control_enable = 1u << 0;
        constexpr u32 group1_enable  = 1u << 1;

        constexpr u32 priority_mask_all = 0xf0;
        constexpr u32 binary_point_1bit = 3;

        constexpr u32 irq_id_mask = 0x3ff;

        u32 distributor = 0;
        u32 interface   = 0;

        [[nodiscard]] volatile u32& word(u32 base, u32 offset) {
            return *reinterpret_cast<volatile u32*>(static_cast<usz>(base) + offset);
        }
    } // namespace

    bool initialize(u32 distributor_base, u32 cpu_interface_base) {
        if (distributor_base == 0 || cpu_interface_base == 0)
            return false;

        distributor = distributor_base;
        interface   = cpu_interface_base;

        // Priority mask and grouping before enabling anything.
        word(interface, cpu_binary_point) = binary_point_1bit;
        word(interface, cpu_priority)     = priority_mask_all;

        word(distributor, distributor_control) = control_enable | group1_enable;
        word(interface, cpu_control)           = control_enable | group1_enable;

        return true;
    }

    void enable_interrupt(u32 irq) {
        if (irq >= 1020)
            return;

        word(distributor, distributor_enable + (irq / 32) * 4) = 1u << (irq % 32);
    }

    void disable_interrupt(u32 irq) {
        if (irq >= 1020)
            return;

        word(distributor, distributor_enable + 0x80 + (irq / 32) * 4) = 1u << (irq % 32);
    }

    void set_priority(u32 irq, u8 priority) {
        if (irq >= 1020)
            return;

        auto* bytes = reinterpret_cast<volatile u8*>(static_cast<usz>(distributor) +
                                                     distributor_priority);

        bytes[irq] = priority;
    }

    void set_target(u32 irq, u8 targets) {
        if (irq >= 1020)
            return;

        auto* bytes = reinterpret_cast<volatile u8*>(static_cast<usz>(distributor) +
                                                     distributor_target);

        bytes[irq] = targets;
    }

    void set_group(u32 irq, bool group_one) {
        if (irq >= 1020)
            return;

        const u32 bit = 1u << (irq % 32);

        if (group_one)
            word(distributor, distributor_group + (irq / 32) * 4) |= bit;
        else
            word(distributor, distributor_group + (irq / 32) * 4) &= ~bit;
    }

    u32 acknowledge() {
        return word(interface, cpu_acknowledge) & irq_id_mask;
    }

    void end(u32 irq) {
        word(interface, cpu_end) = irq;
    }
} // namespace astia::arch::armv7::gicv2
