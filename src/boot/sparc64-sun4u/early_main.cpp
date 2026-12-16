#include <astia/common.hpp>

#include "board.hpp"
#include "mmu.hpp"
#include "serial.hpp"
#include "timer.hpp"

extern "C" astia::u64 handoff_regs[8];
extern "C" char       __image_end[];
extern "C" char       astia_sparc64_trap_table[];
extern "C" astia::u64 timer_ticks;
extern "C" astia::u64 timer_interval;
extern "C" astia::u64 bad_trap_count;

namespace {
    using namespace astia::plat::sparc64_sun4u;
    namespace mmu    = astia::arch::sparc64::mmu;
    namespace serial = astia::arch::sparc64::serial;
    namespace timer  = astia::arch::sparc64::timer;

    // 10 ms at the 100 MHz %tick clock, five interrupts for the proof.
    constexpr astia::u64 timer_interval_ticks = 1000000;
    constexpr astia::u64 timer_proof_ticks    = 5;

    [[nodiscard]] astia::u64 read_pstate() {
        astia::u64 value = 0;

        __asm__ volatile("rdpr %%pstate, %0" : "=r"(value));

        return value;
    }

    [[nodiscard]] astia::u64 read_cwp() {
        astia::u64 value = 0;

        __asm__ volatile("rdpr %%cwp, %0" : "=r"(value));

        return value;
    }

    [[nodiscard]] astia::u64 read_tl() {
        astia::u64 value = 0;

        __asm__ volatile("rdpr %%tl, %0" : "=r"(value));

        return value;
    }

    [[nodiscard]] astia::u64 read_tba() {
        astia::u64 value = 0;

        __asm__ volatile("rdpr %%tba, %0" : "=r"(value));

        return value;
    }

    void install_trap_table() {
        __asm__ volatile("wrpr %0, %%tba" : : "r"(astia_sparc64_trap_table)
                                           : "memory");
        __asm__ volatile("membar #Sync" : : : "memory");
    }

    [[noreturn]] void fail(const char* reason) {
        serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: FAIL");
        serial::write_line(reason);
        timer::halt();
    }
} // namespace

extern "C" void astia_sparc64_early_main() {
    serial::initialize();

    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: EARLY STAGE");

    for (astia::u32 index = 0; index < 8; ++index) {
        serial::write("handoff: o");
        serial::write(static_cast<char>('0' + index));
        serial::write('=');
        serial::write_hex(handoff_regs[index], 16);
        serial::write_line("");
    }

    serial::write("handoff: pstate=");
    serial::write_hex(read_pstate(), 4);
    serial::write(" cwp=");
    serial::write_hex(read_cwp(), 2);
    serial::write(" tl=");
    serial::write_hex(read_tl(), 2);
    serial::write(" tba=");
    serial::write_hex(read_tba(), 16);
    serial::write_line("");

    serial::write("console: lsr=");
    serial::write_hex(serial::line_status(), 2);
    serial::write_line("");

    // Everything the stage executes or touches from here on must stay in
    // both TLBs: the trap table and handlers have no TSB miss path yet.
    if (!mmu::lock_kernel_working_set(kernel_virtual_base,
                                     reinterpret_cast<astia::u64>(__image_end),
                                     kernel_virtual_base - 0x400000))
        fail("locking the kernel TLB working set failed");

    install_trap_table();

    serial::write("traps: tba=");
    serial::write_hex(read_tba(), 16);
    serial::write_line("");
    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: TRAP TABLE");

    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: MMU LOCKED");

    timer::set_interval(timer_interval_ticks);
    timer::reset_tick_count();
    timer::arm();
    timer::enable_interrupts();

    const astia::u64 deadline =
        timer::read_tick() + timer_interval_ticks * (timer_proof_ticks + 2);

    while (timer_ticks < timer_proof_ticks && timer::read_tick() < deadline) {
    }

    timer::disable_interrupts();

    serial::write("timer: ticks=");
    serial::write_hex(timer_ticks, 16);
    serial::write(" interval=");
    serial::write_hex(timer_interval, 16);
    serial::write(" bad-traps=");
    serial::write_hex(bad_trap_count, 4);
    serial::write_line("");

    if (timer_ticks != timer_proof_ticks || bad_trap_count != 0)
        fail("timer interrupt proof failed");

    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: TIMER TICK OK");
    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: HALT");

    timer::halt();
}
