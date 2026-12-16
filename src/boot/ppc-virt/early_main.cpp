#include <astia/boot/ppc/virt.hpp>
#include <astia/common.hpp>
#include <astia/core/endian.hpp>
#include <astia/hw/uart16550.hpp>

#include "board.hpp"
#include "cpu.hpp"
#include "exception.hpp"
#include "timer.hpp"
#include "tlb.hpp"

namespace astia::boot::ppc::fdt {
    virt::error parse(const u8* blob, u32 window_size, virt::boot_info& info);
}

namespace {
    using namespace astia::plat::ppc_e500;

    constexpr astia::u32 dtb_window_size = 0x00200000;
    constexpr astia::u32 proof_ticks     = 5;

    astia::hw::uart16550* console = nullptr;

    astia::u32          timer_reload = 0;
    volatile astia::u32 timer_ticks  = 0;
    volatile astia::u32 fault_dump[8]{};

    /// Pre-console fault record: the UART is not reachable until the TLB is
    /// programmed, so an early fault leaves its cause in RAM for the monitor.
    void dump_fault(const astia::arch::ppc::exception_frame& frame) {
        fault_dump[0] = frame.exception;
        fault_dump[1] = astia::arch::ppc::read_spr<26>();
        fault_dump[2] = astia::arch::ppc::read_spr<27>();
        fault_dump[3] = astia::arch::ppc::read_spr<62>();
        fault_dump[4] = astia::arch::ppc::read_spr<61>();
        fault_dump[5] = astia::arch::ppc::read_msr();
        fault_dump[6] = frame.interrupted_stack;

        astia::arch::ppc::halt();
    }

    /// The hint register is only trusted when it points at a plausible,
    /// aligned FDT inside the 32-bit effective address space.
    bool valid_dtb(astia::u32 address) {
        if (address == 0 || (address & 7u) != 0 || address > 0xfffffff0u)
            return false;

        const auto* bytes = reinterpret_cast<const astia::u8*>(address);

        return astia::core::be<astia::u32>::load(bytes) == 0xd00dfeed;
    }

    void timer_handler(astia::arch::ppc::exception_frame&) {
        timer_ticks = timer_ticks + 1;

        if (console != nullptr) {
            console->write("ASTIA PPC BOOT: TIMER TICK ");
            console->write_hex(timer_ticks, 1);
            console->write_line("");
        }

        if (timer_ticks >= proof_ticks)
            astia::arch::ppc::timer::disable_decrementer();
        else
            astia::arch::ppc::timer::acknowledge(timer_reload);
    }

    void fault_reporter(const astia::arch::ppc::exception_frame& frame) {
        if (console == nullptr)
            return;

        console->write("fault: exception=0x");
        console->write_hex(frame.exception, 2);
        console->write(" srr0=0x");
        console->write_hex(astia::arch::ppc::read_spr<26>(), 8);
        console->write(" srr1=0x");
        console->write_hex(astia::arch::ppc::read_spr<27>(), 8);
        console->write(" esr=0x");
        console->write_hex(astia::arch::ppc::read_spr<62>(), 8);
        console->write(" dear=0x");
        console->write_hex(astia::arch::ppc::read_spr<61>(), 8);
        console->write_line("");
    }

    void print_range(astia::hw::uart16550& uart, const char* label,
                     const astia::boot::ppc::virt::address_range& value) {
        uart.write(label);
        uart.write("base=0x");
        uart.write_hex(value.base, 9);
        uart.write(" size=0x");
        uart.write_hex(value.size, 9);
        uart.write_line("");
    }
} // namespace

extern "C" void astia_ppc_early_main(astia::u32 dtb_hint) {
    using namespace astia::boot::ppc::virt;
    namespace ppc_tlb   = astia::arch::ppc::tlb;
    namespace ppc_timer = astia::arch::ppc::timer;

    boot_info info{};

    info.dtb_address = dtb_hint;

    astia::arch::ppc::install_vectors();
    astia::arch::ppc::set_fault_reporter(dump_fault);

    error parse_error = error::bad_window;

    if (valid_dtb(dtb_hint)) {
        const auto* blob = reinterpret_cast<const astia::u8*>(dtb_hint);

        info.dtb_size = astia::core::be<astia::u32>::load(blob + 4);
        parse_error   = astia::boot::ppc::fdt::parse(blob, dtb_window_size, info);
    }

    // Documented platform fallbacks: the DTB is preferred, but a diagnostic
    // must still be possible when it is missing or malformed.
    if (info.memory_count == 0) {
        info.memory[0]    = {0, fallback_ram_size};
        info.memory_count = 1;
    }

    if (info.ccsr.size == 0)
        info.ccsr = {ccsr_physical_base, ccsr_size};

    if (info.uart.size == 0)
        info.uart = {info.ccsr.base + uart_offset, 0x100};

    if (info.uart_clock_hz == 0)
        info.uart_clock_hz = uart_clock_hz;

    if (info.timebase_hz == 0)
        info.timebase_hz = timebase_hz;

    // The console must fall inside the device window that gets mapped.  The
    // ppce500 SoC has a single range; a multi-range bus could place the UART
    // in another one, so map the 1 MiB region around it in that case.
    if (info.uart.base < info.ccsr.base ||
        info.uart.base + info.uart.size > info.ccsr.base + info.ccsr.size) {
        info.ccsr.base = info.uart.base & ~astia::u64{0xfffff};
        info.ccsr.size = 0x00100000;
    }

    // The DTB lives in RAM and the console is behind the 36-bit CCSR, so the
    // first translation map covers both before anything is printed.  TS=0
    // windows go in first: they serve real-mode accesses during setup and
    // exception handlers, which Book E enters with MSR[IS] cleared.  TS=1
    // windows then serve normal execution once both MSR bits are on.
    if (!ppc_tlb::map_region(info.memory[0].base, info.memory[0].base,
                             info.memory[0].size, false, false) ||
        !ppc_tlb::map_region(ccsr_effective_base, info.ccsr.base, info.ccsr.size, true,
                             false) ||
        !ppc_tlb::map_region(info.memory[0].base, info.memory[0].base,
                             info.memory[0].size, false, true) ||
        !ppc_tlb::map_region(ccsr_effective_base, info.ccsr.base, info.ccsr.size, true,
                             true))
        astia::arch::ppc::halt();

    ppc_tlb::synchronize();
    ppc_tlb::enable_translation();

    const astia::u32 uart_base =
        ccsr_effective_base + static_cast<astia::u32>(info.uart.base - info.ccsr.base);

    astia::hw::uart16550 uart{uart_base};

    uart.initialize(info.uart_clock_hz);

    console = &uart;

    uart.write_line("ASTIA PPC BOOT: EARLY STAGE");
    uart.write_line("ASTIA PPC BOOT: MMU ON");

    uart.write("dtb: address=0x");
    uart.write_hex(dtb_hint, 8);
    uart.write(" size=0x");
    uart.write_hex(info.dtb_size, 8);
    uart.write(" parse=0x");
    uart.write_hex(static_cast<astia::u32>(parse_error), 2);
    uart.write(" (");
    uart.write(describe(parse_error));
    uart.write_line(")");

    print_range(uart, "memory: ", info.memory[0]);
    print_range(uart, "ccsr: ", info.ccsr);
    print_range(uart, "uart: ", info.uart);

    uart.write("uart: ea=0x");
    uart.write_hex(uart_base, 8);
    uart.write(" clock=0x");
    uart.write_hex(info.uart_clock_hz, 8);
    uart.write_line("");

    uart.write("timebase: 0x");
    uart.write_hex(info.timebase_hz, 8);
    uart.write(" msr=0x");
    uart.write_hex(astia::arch::ppc::read_msr(), 8);
    uart.write(" tlb-entries=0x");
    uart.write_hex(ppc_tlb::used_entries(), 2);
    uart.write_line("");

    astia::arch::ppc::install_vectors();
    astia::arch::ppc::set_fault_reporter(fault_reporter);
    astia::arch::ppc::set_handler(
        static_cast<astia::u32>(astia::arch::ppc::exception_number::decrementer),
        timer_handler);
    uart.write_line("ASTIA PPC BOOT: EXCEPTION VECTORS");

    // Roughly 15 ms at the ppce500 timebase.  A shift avoids the 32-bit
    // divide helper in the purely diagnostic interval computation.
    timer_reload = info.timebase_hz >> 6;

    ppc_timer::acknowledge(timer_reload);
    ppc_timer::enable_decrementer();

    uart.write("timer: reload=0x");
    uart.write_hex(timer_reload, 8);
    uart.write_line("");
    uart.write_line("ASTIA PPC BOOT: TIMER ARMED");

    ppc_timer::enable_external_interrupt();

    while (timer_ticks < proof_ticks) {
        asm volatile("nop");
    }

    uart.write_line("ASTIA PPC BOOT: TIMER PROOF OK");

    ppc_timer::disable_external_interrupt();
    astia::arch::ppc::halt();
}
