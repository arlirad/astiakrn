#include <astia/boot/riscv32/fdt.hpp>
#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

#include "board.hpp"
#include "csr.hpp"
#include "irq.hpp"
#include "page_map.hpp"
#include "plic.hpp"
#include "sbi.hpp"
#include "timer.hpp"

extern "C" char __trap_vector[];

namespace {
    using namespace astia::plat::riscv32_virt;

    constexpr astia::u32 tick_interval_ms = 10;
    constexpr astia::u32 proof_ticks      = 5;

    constexpr astia::u32 fallback_timebase_frequency = 10000000;
    constexpr astia::u32 dtb_window_size             = 0x100000;
    constexpr astia::u32 dtb_scan_window             = 0x100000;

    /// True only when the hint points into RAM and the FDT magic is there.
    /// The hint register is preserved by the entry and never trusted.
    bool fdt_at(astia::u32 address) {
        if (address == 0 || (address & 7u) != 0 || address < ram_base)
            return false;

        // ram_base + ram_window reaches 4 GiB, which does not fit a u32.
        const astia::u64 window_end =
            static_cast<astia::u64>(ram_base) + static_cast<astia::u64>(ram_window);

        if (static_cast<astia::u64>(address) >= window_end)
            return false;

        const auto* bytes =
            reinterpret_cast<const astia::u8*>(static_cast<astia::usz>(address));

        const astia::u32 magic = (static_cast<astia::u32>(bytes[0]) << 24) |
                                 (static_cast<astia::u32>(bytes[1]) << 16) |
                                 (static_cast<astia::u32>(bytes[2]) << 8) |
                                 static_cast<astia::u32>(bytes[3]);

        return magic == 0xd00dfeedu;
    }

    astia::u32 locate_dtb(astia::u32 hint) {
        if (fdt_at(hint))
            return hint;

        for (astia::u32 offset = 0; offset < dtb_scan_window; offset += 8) {
            const astia::u32 address = ram_base + offset;

            if (fdt_at(address))
                return address;
        }

        return 0;
    }

    [[noreturn]] void halt() {
        while (true) {
            astia::arch::riscv32::csr::wait_for_interrupt();
        }
    }
} // namespace

extern "C" void astia_riscv32_early_main(astia::u32 hart_id, astia::u32 dtb_hint) {
    astia::hw::uart16550 console{astia::plat::riscv32_virt::uart_base};

    console.initialize(astia::plat::riscv32_virt::uart_clock);

    console.write_line("ASTIA RISCV32 VIRT BOOT: EARLY STAGE");

    console.write("entry: hart=0x");
    console.write_hex(hart_id, 8);
    console.write(" dtb=0x");
    console.write_hex(dtb_hint, 8);
    console.write(" sstatus=0x");
    console.write_hex(astia::arch::riscv32::csr::read_sstatus(), 8);
    console.write_line("");

    const astia::u32 dtb_base = locate_dtb(dtb_hint);
    if (dtb_base == 0) {
        console.write_line("fdt: not found");
        halt();
    }

    astia::boot::riscv32::virt::boot_info info{};

    const astia::boot::riscv32::fdt::error parse_error = astia::boot::riscv32::fdt::parse(
        reinterpret_cast<const astia::u8*>(static_cast<astia::usz>(dtb_base)),
        dtb_window_size,
        astia::boot::riscv32::fdt::console_policy{
            astia::plat::riscv32_virt::uart_base,
            static_cast<astia::u32>(astia::plat::riscv32_virt::uart_size)},
        astia::boot::riscv32::fdt::plic_policy{
            astia::plat::riscv32_virt::plic_base,
            static_cast<astia::u32>(astia::plat::riscv32_virt::plic_size)},
        info);

    if (parse_error != astia::boot::riscv32::fdt::error::none) {
        console.write("fdt: error=");
        console.write_line(astia::boot::riscv32::fdt::describe(parse_error));
        halt();
    }

    console.write("fdt: at=0x");
    console.write_hex(dtb_base, 8);
    console.write(" size=0x");
    console.write_hex(info.dtb_size, 8);

    for (astia::usz index = 0; index < info.memory_count; ++index) {
        console.write(" memory=0x");
        console.write_hex(info.memory[index].base, 8);
        console.write("+0x");
        console.write_hex(info.memory[index].size, 8);
    }

    console.write(" console=");
    console.write_line(info.console_path);

    console.write("plic: base=0x");
    console.write_hex(info.plic.base, 8);
    console.write(" size=0x");
    console.write_hex(info.plic.size, 8);
    console.write(" timebase=0x");
    console.write_hex(info.timebase_frequency, 8);
    console.write_line("");

    // Sv32 identity map: devices below RAM, RAM itself, then satp.
    const astia::u64 memory_base =
        info.memory_count != 0 ? info.memory[0].base : ram_base;
    const astia::u64 memory_size =
        info.memory_count != 0 ? info.memory[0].size : 0x10000000;

    if (!astia::arch::riscv32::page_map::enable_identity(memory_base, memory_size)) {
        console.write_line("page-map: error");
        halt();
    }

    console.write_line("ASTIA RISCV32 VIRT BOOT: SV32 ON");
    console.write("page-map: satp=0x");
    console.write_hex(astia::arch::riscv32::csr::read_satp(), 8);
    console.write(" uart-lsr=0x");
    console.write_hex(console.read_line_status(), 8);
    console.write_line("");

    astia::arch::riscv32::csr::write_stvec(
        static_cast<astia::u32>(reinterpret_cast<astia::usz>(__trap_vector)));

    console.write("trap: stvec=0x");
    console.write_hex(astia::arch::riscv32::csr::read_stvec(), 8);
    console.write_line("");
    console.write_line("ASTIA RISCV32 VIRT BOOT: EXCEPTION VECTORS");

    const astia::u32 plic_context = astia::arch::riscv32::plic::context_for_hart(hart_id);

    astia::arch::riscv32::plic::initialize(static_cast<astia::u32>(info.plic.base),
                                           plic_context);
    astia::boot::riscv32::virt::irq::configure(
        &console, static_cast<astia::u32>(info.plic.base), plic_context);

    console.write("plic: context=0x");
    console.write_hex(plic_context, 8);
    console.write_line("");
    console.write_line("ASTIA RISCV32 VIRT BOOT: PLIC READY");

    const astia::u32 frequency = info.timebase_frequency != 0
                                     ? info.timebase_frequency
                                     : fallback_timebase_frequency;
    // 10 ms of timebase ticks, kept in 32-bit arithmetic on RV32.
    const astia::u32 interval = frequency / (1000u / tick_interval_ms);

    astia::boot::riscv32::virt::irq::set_timer_interval(interval);
    astia::arch::riscv32::timer::set_interval(interval);

    console.write("timer: frequency=0x");
    console.write_hex(frequency, 8);
    console.write(" interval=0x");
    console.write_hex(interval, 8);
    console.write_line("");

    console.write_line("ASTIA RISCV32 VIRT BOOT: TIMER ARMED");

    // Enable only after the marker is out: the IRQ handler shares this UART
    // and would otherwise interleave its output with the line.
    astia::arch::riscv32::csr::set_sie(
        astia::arch::riscv32::plic::supervisor_external_interrupt);
    astia::arch::riscv32::timer::enable_interrupt();

    while (astia::boot::riscv32::virt::irq::timer_ticks < proof_ticks) {
        astia::arch::riscv32::csr::wait_for_interrupt();
    }

    astia::arch::riscv32::timer::disable_interrupt();

    console.write("timer: delivered=0x");
    console.write_hex(astia::boot::riscv32::virt::irq::timer_ticks, 8);
    console.write(" time=0x");
    console.write_hex(astia::arch::riscv32::timer::read_time(), 16);
    console.write_line("");
    console.write_line("ASTIA RISCV32 VIRT BOOT: TIMER TICK OK");

    astia::arch::riscv32::sbi::shutdown();
}
