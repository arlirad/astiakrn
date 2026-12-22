#include <astia/boot/riscv64/fdt.hpp>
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
    using namespace astia::plat::riscv64_virt;

    constexpr astia::u32 tick_interval_ms = 10;
    constexpr astia::u64 proof_ticks      = 5;

    constexpr astia::u32 fallback_timebase_frequency = 10000000;
    constexpr astia::u32 dtb_window_size             = 0x100000;
    constexpr astia::u64 dtb_scan_window             = 0x100000;

    /// True only when the hint points into RAM and the FDT magic is there.
    /// The hint register is preserved by the entry and never trusted.
    bool fdt_at(astia::u64 address) {
        if (address == 0 || (address & 7u) != 0 || address < ram_base ||
            address >= ram_base + ram_window)
            return false;

        const auto* bytes = reinterpret_cast<const astia::u8*>(address);

        const astia::u32 magic = (static_cast<astia::u32>(bytes[0]) << 24) |
                                 (static_cast<astia::u32>(bytes[1]) << 16) |
                                 (static_cast<astia::u32>(bytes[2]) << 8) |
                                 static_cast<astia::u32>(bytes[3]);

        return magic == 0xd00dfeedu;
    }

    astia::u64 locate_dtb(astia::u64 hint) {
        if (fdt_at(hint))
            return hint;

        for (astia::u64 offset = 0; offset < dtb_scan_window; offset += 8) {
            if (fdt_at(ram_base + offset))
                return ram_base + offset;
        }

        return 0;
    }

    [[noreturn]] void halt() {
        while (true) {
            astia::arch::riscv64::csr::wait_for_interrupt();
        }
    }
} // namespace

extern "C" void astia_riscv64_early_main(astia::u64 hart_id, astia::u64 dtb_hint) {
    astia::hw::uart16550 console{astia::plat::riscv64_virt::uart_base};

    console.initialize(static_cast<astia::u32>(astia::plat::riscv64_virt::uart_clock));

    console.write_line("ASTIA RISCV VIRT BOOT: EARLY STAGE");

    console.write("entry: hart=0x");
    console.write_hex(hart_id, 8);
    console.write(" dtb=0x");
    console.write_hex(dtb_hint, 16);
    console.write(" sstatus=0x");
    console.write_hex(astia::arch::riscv64::csr::read_sstatus(), 16);
    console.write_line("");

    const astia::u64 dtb_base = locate_dtb(dtb_hint);
    if (dtb_base == 0) {
        console.write_line("fdt: not found");
        halt();
    }

    astia::boot::riscv64::virt::boot_info info{};

    const astia::boot::riscv64::fdt::error parse_error = astia::boot::riscv64::fdt::parse(
        reinterpret_cast<const astia::u8*>(dtb_base), dtb_window_size,
        astia::boot::riscv64::fdt::console_policy{
            astia::plat::riscv64_virt::uart_base,
            static_cast<astia::u32>(astia::plat::riscv64_virt::uart_size)},
        astia::boot::riscv64::fdt::plic_policy{
            astia::plat::riscv64_virt::plic_base,
            static_cast<astia::u32>(astia::plat::riscv64_virt::plic_size)},
        info);

    if (parse_error != astia::boot::riscv64::fdt::error::none) {
        console.write("fdt: error=");
        console.write_line(astia::boot::riscv64::fdt::describe(parse_error));
        halt();
    }

    console.write("fdt: at=0x");
    console.write_hex(dtb_base, 16);
    console.write(" size=0x");
    console.write_hex(info.dtb_size, 8);

    for (astia::usz index = 0; index < info.memory_count; ++index) {
        console.write(" memory=0x");
        console.write_hex(info.memory[index].base, 16);
        console.write("+0x");
        console.write_hex(info.memory[index].size, 16);
    }

    console.write(" console=");
    console.write_line(info.console_path);

    console.write("plic: base=0x");
    console.write_hex(info.plic.base, 16);
    console.write(" size=0x");
    console.write_hex(info.plic.size, 16);
    console.write(" timebase=0x");
    console.write_hex(info.timebase_frequency, 8);
    console.write_line("");

    // Sv39 identity map: devices below RAM, RAM itself, then satp.
    const astia::u64 memory_base =
        info.memory_count != 0 ? info.memory[0].base : ram_base;
    const astia::u64 memory_size =
        info.memory_count != 0 ? info.memory[0].size : 0x10000000;

    if (!astia::arch::riscv64::page_map::enable_identity(memory_base, memory_size)) {
        console.write_line("page-map: error");
        halt();
    }

    console.write_line("ASTIA RISCV VIRT BOOT: SV39 ON");
    console.write("page-map: satp=0x");
    console.write_hex(astia::arch::riscv64::csr::read_satp(), 16);
    console.write(" uart-lsr=0x");
    console.write_hex(console.read_line_status(), 8);
    console.write_line("");

    astia::arch::riscv64::csr::write_stvec(reinterpret_cast<astia::u64>(__trap_vector));

    console.write("trap: stvec=0x");
    console.write_hex(astia::arch::riscv64::csr::read_stvec(), 16);
    console.write_line("");
    console.write_line("ASTIA RISCV VIRT BOOT: EXCEPTION VECTORS");

    const astia::u32 plic_context =
        astia::arch::riscv64::plic::context_for_hart(static_cast<astia::u32>(hart_id));

    astia::arch::riscv64::plic::initialize(info.plic.base, plic_context);
    astia::boot::riscv64::virt::irq::configure(&console, info.plic.base, plic_context);

    console.write("plic: context=0x");
    console.write_hex(plic_context, 8);
    console.write_line("");
    console.write_line("ASTIA RISCV VIRT BOOT: PLIC READY");

    const astia::u32 frequency = info.timebase_frequency != 0
                                     ? info.timebase_frequency
                                     : fallback_timebase_frequency;
    const astia::u64 interval =
        static_cast<astia::u64>(frequency) / (1000u / tick_interval_ms);

    astia::boot::riscv64::virt::irq::set_timer_interval(interval);
    astia::arch::riscv64::timer::set_interval(interval);

    console.write("timer: frequency=0x");
    console.write_hex(frequency, 8);
    console.write(" interval=0x");
    console.write_hex(interval, 16);
    console.write_line("");

    astia::arch::riscv64::csr::set_sie(
        astia::arch::riscv64::plic::supervisor_external_interrupt);
    astia::arch::riscv64::timer::enable_interrupt();

    console.write_line("ASTIA RISCV VIRT BOOT: TIMER ARMED");

    while (astia::boot::riscv64::virt::irq::timer_ticks < proof_ticks) {
        astia::arch::riscv64::csr::wait_for_interrupt();
    }

    astia::arch::riscv64::timer::disable_interrupt();

    console.write("timer: delivered=0x");
    console.write_hex(astia::boot::riscv64::virt::irq::timer_ticks, 16);
    console.write(" time=0x");
    console.write_hex(astia::arch::riscv64::timer::read_time(), 16);
    console.write_line("");
    console.write_line("ASTIA RISCV VIRT BOOT: TIMER TICK OK");

    astia::arch::riscv64::sbi::shutdown();
}
