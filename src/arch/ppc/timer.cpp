#include "timer.hpp"

#include "cpu.hpp"

namespace astia::arch::ppc::timer {
    namespace {
        constexpr u32 spr_decrementer = 22;
        constexpr u32 spr_tsr         = 336;
        constexpr u32 spr_tcr         = 340;

        // TCR[DIE] enables decrementer exceptions.  TSR[DIS] reports a
        // pending decrementer interrupt and is cleared by writing one.
        constexpr u32 tcr_decrementer_interrupt = 0x04000000;
        constexpr u32 tsr_decrementer_pending   = 0x08000000;

        u32 timebase_frequency = 0;
    } // namespace

    void set_frequency(u32 hz) {
        timebase_frequency = hz;
    }

    u32 frequency() {
        return timebase_frequency;
    }

    u64 timebase() {
        u32 upper = 0;
        u32 lower = 0;
        u32 check = 0;

        do {
            asm volatile("mftbu %0" : "=r"(upper));
            asm volatile("mftbl %0" : "=r"(lower));
            asm volatile("mftbu %0" : "=r"(check));
        } while (upper != check);

        return (static_cast<u64>(upper) << 32) | lower;
    }

    u32 timebase_low() {
        u32 value = 0;

        asm volatile("mftbl %0" : "=r"(value));

        return value;
    }

    void set_decrementer(u32 ticks) {
        write_spr<spr_decrementer>(ticks);
    }

    u32 decrementer() {
        return read_spr<spr_decrementer>();
    }

    void enable_decrementer() {
        write_spr<spr_tcr>(read_spr<spr_tcr>() | tcr_decrementer_interrupt);
    }

    void disable_decrementer() {
        write_spr<spr_tcr>(read_spr<spr_tcr>() & ~tcr_decrementer_interrupt);
    }

    void acknowledge(u32 reload) {
        write_spr<spr_tsr>(tsr_decrementer_pending);
        set_decrementer(reload);
    }

    void enable_external_interrupt() {
        write_msr(read_msr() | msr_external_interrupt);
        instruction_sync();
    }

    void disable_external_interrupt() {
        write_msr(read_msr() & ~msr_external_interrupt);
        instruction_sync();
    }
} // namespace astia::arch::ppc::timer
