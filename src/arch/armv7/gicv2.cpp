#include "gicv2.hpp"

#include <astia/atomic.hpp>

namespace astia::arch::armv7::gicv2 {
    namespace {
        constexpr u32 distributor_control  = 0x000;
        constexpr u32 distributor_type     = 0x004;
        constexpr u32 distributor_group    = 0x080;
        constexpr u32 distributor_enable   = 0x100;
        constexpr u32 distributor_pending  = 0x200;
        constexpr u32 distributor_priority = 0x400;
        constexpr u32 distributor_target   = 0x800;
        constexpr u32 distributor_config   = 0xc00;
        constexpr u32 distributor_sgi      = 0xf00;

        constexpr u32 cpu_control      = 0x0000;
        constexpr u32 cpu_priority     = 0x0004;
        constexpr u32 cpu_binary_point = 0x0008;
        constexpr u32 cpu_acknowledge  = 0x000c;
        constexpr u32 cpu_end          = 0x0010;

        constexpr u32 control_enable = 1u << 0;
        constexpr u32 group1_enable  = 1u << 1;

        constexpr u32 priority_mask_all = 0xf0;
        constexpr u32 binary_point_1bit = 3;

        /// The distributor is set up once by the boot CPU, but every core
        /// reads it afterwards; atomics keep that publication defined.
        astia::atomic<u32> distributor{0};
        /// The CPU interface base is the same address on every core (the
        /// registers are banked), yet each core stores it for itself.
        astia::atomic<u32> interface{0};
        /// GICD_TYPER.SecurityExtn, latched with the distributor setup.
        astia::atomic<u32> has_security_extensions{0};

        [[nodiscard]] volatile u32& word(u32 base, u32 offset) {
            return *reinterpret_cast<volatile u32*>(static_cast<usz>(base) + offset);
        }
    } // namespace

    bool initialize_distributor(u32 distributor_base) {
        if (distributor_base == 0)
            return false;

        distributor.store(distributor_base, astia::memory_order::release);

        // Latch the security state before any group decision is made.
        const u32 type = word(distributor_base, distributor_type);

        has_security_extensions.store((type >> 10) & 1u, astia::memory_order::release);

        word(distributor_base, distributor_control) = control_enable | group1_enable;

        return true;
    }

    bool security_extensions() {
        return has_security_extensions.load(astia::memory_order::acquire) != 0;
    }

    u32 cpu_interface_count() {
        const u32 base = distributor.load(astia::memory_order::acquire);
        if (base == 0)
            return 0;

        // GICD_TYPER.CPUNumber holds the highest implemented CPU-interface
        // number, encoded minus one.  A GICv2 tops out at eight interfaces.
        return ((word(base, distributor_type) >> 5) & 0x7u) + 1;
    }

    bool initialize_cpu_interface(u32 cpu_interface_base) {
        if (cpu_interface_base == 0)
            return false;

        interface.store(cpu_interface_base, astia::memory_order::release);

        // Priority mask and grouping before enabling anything.  The banked
        // registers belong to the core running this code.
        word(cpu_interface_base, cpu_binary_point) = binary_point_1bit;
        word(cpu_interface_base, cpu_priority)     = priority_mask_all;
        word(cpu_interface_base, cpu_control)      = control_enable | group1_enable;

        return true;
    }

    bool initialize(u32 distributor_base, u32 cpu_interface_base) {
        return initialize_distributor(distributor_base) &&
               initialize_cpu_interface(cpu_interface_base);
    }

    void enable_interrupt(u32 irq) {
        const u32 base = distributor.load(astia::memory_order::acquire);

        if (base == 0 || irq >= 1020)
            return;

        word(base, distributor_enable + (irq / 32) * 4) = 1u << (irq % 32);
    }

    void disable_interrupt(u32 irq) {
        const u32 base = distributor.load(astia::memory_order::acquire);

        if (base == 0 || irq >= 1020)
            return;

        word(base, distributor_enable + 0x80 + (irq / 32) * 4) = 1u << (irq % 32);
    }

    void clear_pending(u32 irq) {
        const u32 base = distributor.load(astia::memory_order::acquire);

        if (base == 0 || irq >= 1020)
            return;

        word(base, distributor_pending + (irq / 32) * 4) = 1u << (irq % 32);
    }

    void set_priority(u32 irq, u8 priority) {
        const u32 base = distributor.load(astia::memory_order::acquire);

        if (base == 0 || irq >= 1020)
            return;

        auto* bytes =
            reinterpret_cast<volatile u8*>(static_cast<usz>(base) + distributor_priority);

        bytes[irq] = priority;
    }

    void set_target(u32 irq, u8 targets) {
        const u32 base = distributor.load(astia::memory_order::acquire);

        if (base == 0 || irq >= 1020)
            return;

        auto* bytes =
            reinterpret_cast<volatile u8*>(static_cast<usz>(base) + distributor_target);

        bytes[irq] = targets;
    }

    void set_config(u32 irq, bool edge) {
        const u32 base = distributor.load(astia::memory_order::acquire);

        if (base == 0 || irq >= 1020)
            return;

        // Two bits per interrupt; bit 1 selects edge-sensitive and bit 0 is
        // reserved (GICv2 architecture, GICD_ICFGR).
        const u32 shift = (irq % 16) * 2 + 1;
        const u32 bit   = 1u << shift;

        volatile u32& config = word(base, distributor_config + (irq / 16) * 4);

        if (edge)
            config |= bit;
        else
            config &= ~bit;
    }

    void set_group(u32 irq, bool group_one) {
        const u32 base = distributor.load(astia::memory_order::acquire);

        if (base == 0 || irq >= 1020)
            return;

        const u32 bit = 1u << (irq % 32);

        if (group_one)
            word(base, distributor_group + (irq / 32) * 4) |= bit;
        else
            word(base, distributor_group + (irq / 32) * 4) &= ~bit;
    }

    void send_sgi(u32 irq, u8 targets) {
        const u32 base = distributor.load(astia::memory_order::acquire);

        if (base == 0 || irq > 15 || targets == 0)
            return;

        // Make the caller's prior stores visible before the IPI is issued.
        __asm__ volatile("dsb" ::: "memory");

        // NSATT (bit 15): a Non-secure sender signals a Group 1 SGI.  It only
        // has meaning when the GIC implements the Security extensions.
        const u32 nsatt = security_extensions() ? (1u << 15) : 0;

        word(base, distributor_sgi) =
            (irq & 0xfu) | nsatt | (static_cast<u32>(targets) << 16);
    }

    u32 acknowledge() {
        const u32 base = interface.load(astia::memory_order::acquire);
        if (base == 0)
            return spurious_irq;

        return word(base, cpu_acknowledge);
    }

    void end(u32 iar) {
        const u32 base = interface.load(astia::memory_order::acquire);
        if (base == 0)
            return;

        word(base, cpu_end) = iar;
    }
} // namespace astia::arch::armv7::gicv2
