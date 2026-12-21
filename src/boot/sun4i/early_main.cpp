#include <astia/common.hpp>

#include "arch/armv7/sun4i_ccu.hpp"
#include "arch/armv7/sun4i_intc.hpp"
#include "arch/armv7/sun4i_timer.hpp"
#include "board.hpp"
#include "cpu.hpp"
#include "irq.hpp"
#include "sun4i_uart.hpp"

extern "C" char __vector_table[];

namespace {
    using namespace astia::plat::sun4i;

    constexpr astia::u32 tick_interval_ms = 10;
    constexpr astia::u64 proof_ticks      = 5;

    // OSC24M drives Timer0; 10 ms per tick.
    constexpr astia::u32 timer_interval = timer_clock_hz / (1000u / tick_interval_ms);

    // u-boot hands the kernel either ATAGS or a DTB in r2 (and the machine id
    // in r1).  Both formats start with a magic word at an aligned address.
    constexpr astia::u32 atags_magic = 0x54410001;
    constexpr astia::u32 fdt_magic   = 0xd00dfeed;

    bool in_ram(astia::u64 address) {
        return address >= ram_base && address < ram_base + ram_window;
    }

    astia::u32 magic_at(astia::u32 address) {
        if (address == 0 || (address & 3u) != 0 || !in_ram(address))
            return 0;

        return *reinterpret_cast<const volatile astia::u32*>(address);
    }

    [[noreturn]] void halt() {
        while (true) {
            // "memory": the IRQ path updates globals behind the loop's back.
            __asm__ volatile("wfi" ::: "memory");
        }
    }
} // namespace

// 32-bit parameters: start.S hands the preserved registers over in r0-r2,
// which is exactly the AAPCS placement for three 32-bit arguments.
extern "C" void astia_armv7_early_main(astia::u32 dtb_hint, astia::u32 machine_id,
                                       astia::u32 entry_r0) {
    astia::plat::sun4i::sun4i_uart console{astia::plat::sun4i::uart0_base};

    // Firmware may leave the UART module gated; open it before the first
    // register access.  QEMU's CCM model stores the gate without side effects.
    astia::plat::sun4i::ccu::enable_uart0();

    console.initialize(astia::plat::sun4i::uart_clock_hz);

    console.write_line("ASTIA SUN4I A10 BOOT: EARLY STAGE");

    console.write("entry: r0=0x");
    console.write_hex(entry_r0, 8);
    console.write(" r1=0x");
    console.write_hex(machine_id, 8);
    console.write(" r2=0x");
    console.write_hex(dtb_hint, 8);
    console.write(" cpsr=0x");
    console.write_hex(astia::arch::armv7::cpu::read_cpsr(), 8);
    console.write_line("");

    const astia::u32 hint_magic = magic_at(dtb_hint);

    console.write("handoff: r2magic=0x");
    console.write_hex(hint_magic, 8);

    if (hint_magic == fdt_magic)
        console.write(" (fdt)");
    else if (hint_magic == atags_magic)
        console.write(" (atags)");
    else
        console.write(" (none)");

    console.write_line("");

    astia::arch::armv7::cpu::install_vector_base(__vector_table);

    console.write("exception: vbar=0x");
    console.write_hex(reinterpret_cast<astia::u32>(__vector_table), 8);
    console.write_line("");
    console.write_line("ASTIA SUN4I A10 BOOT: EXCEPTION VECTORS");

    astia::plat::sun4i::intc::initialize();

    console.write("intc: base=0x");
    console.write_hex(astia::plat::sun4i::intc_base, 8);
    console.write(" banks=0x");
    console.write_hex(astia::plat::sun4i::intc::banks, 8);
    console.write_line("");

    astia::plat::sun4i::timer::initialize(timer_interval);
    astia::plat::sun4i::intc::enable(astia::plat::sun4i::timer0_irq);

    console.write("timer: clock=0x");
    console.write_hex(astia::plat::sun4i::timer_clock_hz, 8);
    console.write(" interval=0x");
    console.write_hex(timer_interval, 8);
    console.write_line("");

    astia::plat::sun4i::timer::start();

    console.write_line("ASTIA SUN4I A10 BOOT: TIMER ARMED");

    astia::arch::armv7::cpu::interrupts();

    while (astia::boot::armv7::sun4i::irq::timer_ticks < proof_ticks) {
        astia::arch::armv7::cpu::halt();
    }

    astia::arch::armv7::cpu::nointerrupts();
    astia::plat::sun4i::timer::stop();

    console.write("timer: delivered=0x");
    console.write_hex(astia::boot::armv7::sun4i::irq::timer_ticks, 8);
    console.write(" cur=0x");
    console.write_hex(astia::plat::sun4i::timer::current(), 8);
    console.write_line("");
    console.write_line("ASTIA SUN4I A10 BOOT: TIMER TICK OK");

    // Arch timer contract: the PIT descriptor's counter is monotonic.
    const astia::arch::timers::timer_source source = astia::plat::sun4i::timer::source();
    const astia::u64                        first  = source.counter(source.context);

    for (astia::u32 spin = 0; spin < 0x40000; ++spin) {
        astia::arch::armv7::cpu::relax();
    }

    const astia::u64 delta =
        (source.counter(source.context) - first) & source.counter_mask;

    console.write("timer-source: hz=0x");
    console.write_hex(source.frequency_hz, 8);
    console.write(" mask=0x");
    console.write_hex(source.counter_mask, 8);
    console.write(" max=0x");
    console.write_hex(source.max_interval_ticks, 8);
    console.write_line("");
    console.write("timer-source: delta=0x");
    console.write_hex(delta, 8);
    console.write_line("");

    halt();
}
