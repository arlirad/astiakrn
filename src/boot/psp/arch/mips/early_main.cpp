#include "allegrex.hpp"
#include "board.hpp"
#include "bringup.hpp"
#include "psp_fb.hpp"
#include "psp_uart.hpp"

namespace astia::boot::psp {
    void say(const char* text) {
        plat::psp::uart::write(text);
        plat::psp::fb::write(text);
    }

    void say_line(const char* text) {
        say(text);
        say("\n");
    }

    void say_hex(u32 value) {
        char buffer[9];

        for (u32 index = 0; index < 8; ++index) {
            const u32 nibble = (value >> ((7 - index) * 4)) & 0xF;

            buffer[index] =
                static_cast<char>(nibble < 10 ? '0' + nibble : 'a' + nibble - 10);
        }

        buffer[8] = '\0';

        say(buffer);
    }
} // namespace astia::boot::psp

namespace {
    using namespace astia;
    using namespace astia::boot::psp;
    using namespace astia::plat::psp;

    constexpr u32 tick_us      = 10000; // 100 Hz
    constexpr u32 wanted_ticks = 5;

    u32 now_us() {
        return read32(systime_base);
    }

    void start_systimer0() {
        // jpcsp divides by the prescaler, so set it before starting the
        // timer. 1/48 makes the period count in microseconds.
        write32(systimer0_base + systimer_prescale_num, 1);
        write32(systimer0_base + systimer_prescale_den, 48);
        write32(systimer0_base + systimer_status, systimer_running | systimer_irq_enable |
                                                      (tick_us & systimer_period_mask));

        write32(intc_base + intc_enable0, 1u << irq_systimer0);
    }

    void stop_systimer0() {
        write32(intc_base + intc_enable0, 0);
        write32(systimer0_base + systimer_status, 0);
    }
} // namespace

extern "C" [[noreturn]] void astia_psp_early_main(u32 a0, u32 a1, u32, u32) {
    const bool fb_ok = fb::initialize();

    say_line("ASTIA PSP BOOT: EARLY STAGE");
    say("entry: a0=0x");
    say_hex(a0);
    say(" a1=0x");
    say_hex(a1);
    say(" fb=");
    say_line(fb_ok ? "ok" : "bad-font");

    say("cp0: prid=0x");
    say_hex(cp0::prid());
    say(" status=0x");
    say_hex(cp0::status());
    say(" ebase=0x");
    say_hex(cp0::ebase());
    say("\n");

    start_systimer0();
    say_line("ASTIA PSP BOOT: TIMER ARMED");

    const u32 status = cp0::status();

    cp0::set_status(status | (1u << status_im2_bit) | cp0::status_ie);

    const u32 started = now_us();

    while (astia_psp_timer_ticks < wanted_ticks && now_us() - started < 2000000) {
    }

    cp0::set_status(cp0::status() & ~cp0::status_ie);
    stop_systimer0();

    const u32 elapsed = now_us() - started;

    say("timer: delivered=0x");
    say_hex(astia_psp_timer_ticks);
    say(" elapsed_us=0x");
    say_hex(elapsed);
    say("\n");

    const bool timer_ok = astia_psp_timer_ticks >= wanted_ticks;

    say_line(timer_ok ? "ASTIA PSP BOOT: TIMER TICK OK"
                      : "ASTIA PSP BOOT: TIMER TIMEOUT");

    say_line("ASTIA PSP BOOT: SYSCALL PROBE");

    u32 syscall_at;

    __asm__ volatile(".set push\n\t.set noreorder\n\t"
                     "la %0, 1f\n\t"
                     "1: syscall 0x123\n\t"
                     "nop\n\t"
                     ".set pop"
                     : "=r"(syscall_at)
                     :
                     : "memory");
    say("syscall: insn=0x");
    say_hex(syscall_at);
    say(" epc=0x");
    say_hex(astia_psp_syscall_epc);
    say(" code=0x");
    say_hex(astia_psp_syscall_code);
    say("\n");

    const bool syscall_ok = astia_psp_syscall_epc == syscall_at;

    say_line(syscall_ok ? "ASTIA PSP BOOT: SYSCALL RETURNED"
                        : "ASTIA PSP BOOT: SYSCALL EPC MISMATCH");

    say_line("ASTIA PSP BOOT: HALT");

    // Keep the console on screen long enough for the smoke script's
    // screenshot before jpcsp exits.
    const u32 hold_from = now_us();

    while (now_us() - hold_from < 3000000) {
    }

    uart::debug_exit(timer_ok && syscall_ok ? 0 : 1);
}
