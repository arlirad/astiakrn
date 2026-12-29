#include <astia/arch/user_layout.hpp>
#include <astia/boot/armv7/fdt.hpp>
#include <astia/common.hpp>

#include "board.hpp"
#include "cpu.hpp"
#include "gicv2.hpp"
#include "irq.hpp"
#include "mmu.hpp"
#include "pl011.hpp"
#include "psci.hpp"
#include "scheduler.hpp"
#include "timer.hpp"
#include "timer_source.hpp"
#include "user.hpp"
#include "vfp.hpp"

extern "C" char __vector_table[];

namespace {
    using namespace astia::plat::armv7_virt;

    constexpr astia::u32 tick_interval_ms = 10;
    constexpr astia::u64 proof_ticks      = 5;

    /// True only when the hint points into RAM and the FDT magic is there.
    /// The hint register is preserved by the entry and never trusted.
    bool fdt_at(astia::u64 address) {
        if (address == 0 || (address & 7u) != 0 || address < ram_base ||
            address >= ram_base + ram_window)
            return false;

        const auto* bytes = reinterpret_cast<const astia::u8*>(address);

        const astia::u64 magic = (static_cast<astia::u64>(bytes[0]) << 24) |
                                 (static_cast<astia::u64>(bytes[1]) << 16) |
                                 (static_cast<astia::u64>(bytes[2]) << 8) |
                                 static_cast<astia::u64>(bytes[3]);

        return magic == 0xd00dfeedull;
    }

    [[noreturn]] void halt() {
        while (true) {
            __asm__ volatile("wfi");
        }
    }
} // namespace

// 32-bit parameters: start.S hands the preserved registers over in r0-r2,
// which is exactly the AAPCS placement for three 32-bit arguments.
extern "C" void astia_armv7_early_main(astia::u32 dtb_hint, astia::u32 machine_id,
                                       astia::u32 entry_r0) {
    astia::plat::armv7_virt::pl011_uart console{astia::plat::armv7_virt::pl011_base};

    console.initialize(static_cast<astia::u32>(astia::plat::armv7_virt::pl011_clock));

    console.write_line("ASTIA ARMV7 VIRT BOOT: EARLY STAGE");

    console.write("entry: r0=0x");
    console.write_hex(entry_r0, 8);
    console.write(" r1=0x");
    console.write_hex(machine_id, 8);
    console.write(" r2=0x");
    console.write_hex(dtb_hint, 8);
    console.write(" cpsr=0x");
    console.write_hex(astia::arch::armv7::cpu::read_cpsr(), 8);
    console.write_line("");

    const astia::u64 dtb_base =
        fdt_at(dtb_hint) ? dtb_hint : astia::plat::armv7_virt::ram_base;

    astia::boot::armv7::virt::boot_info info{};

    const astia::boot::armv7::fdt::error parse_error = astia::boot::armv7::fdt::parse(
        reinterpret_cast<const astia::u8*>(dtb_base), 0x100000,
        astia::boot::armv7::fdt::console_policy{
            astia::plat::armv7_virt::pl011_base,
            static_cast<astia::u32>(astia::plat::armv7_virt::pl011_size)},
        info);

    if (parse_error != astia::boot::armv7::fdt::error::none) {
        console.write("fdt: error=");
        console.write_line(astia::boot::armv7::fdt::describe(parse_error));
        halt();
    }

    console.write("fdt: size=0x");
    console.write_hex(info.dtb_size, 8);

    for (astia::usz index = 0; index < info.memory_count; ++index) {
        console.write(" memory=0x");
        console.write_hex(info.memory[index].base, 8);
        console.write("+0x");
        console.write_hex(info.memory[index].size, 8);
    }

    console.write(" console=");
    console.write_line(info.console_path);

    // Install the vector base before the MMU is enabled: with SCTLR.V
    // cleared, an exception between the enable and the VBAR write would
    // vector through whatever VBAR still held.
    astia::arch::armv7::cpu::install_vector_base(__vector_table);

    // Identity-map the device windows below RAM and the RAM window above
    // it.  The user address range below the first device section stays
    // unmapped; the image, stack, and DTB all live in RAM.
    if (!astia::arch::armv7::mmu::map_device_range(
            static_cast<astia::u32>(astia::arch::user_layout_policy::kernel_window_base),
            static_cast<astia::u32>(ram_base)) ||
        !astia::arch::armv7::mmu::map_normal_range(
            static_cast<astia::u32>(ram_base),
            static_cast<astia::u32>(ram_base + ram_window))) {
        console.write_line("mmu: error");
        halt();
    }

    astia::arch::armv7::mmu::configure_direct_map(
        static_cast<astia::u32>(ram_base),
        static_cast<astia::u32>(ram_base + ram_window));

    if (!astia::arch::armv7::mmu::enable()) {
        console.write_line("mmu: error");
        halt();
    }

    console.write_line("ASTIA ARMV7 VIRT BOOT: MMU ON");
    console.write("mmu: sctlr=0x");
    console.write_hex(astia::arch::armv7::mmu::read_sctlr(), 8);
    console.write(" pl011-fr=0x");
    console.write_hex(console.read_flags(), 8);
    console.write_line("");

    console.write("exception: vbar=0x");
    console.write_hex(astia::arch::armv7::cpu::read_vector_base(), 8);
    console.write_line("");

    // The MMU enable must not have disturbed the vector base.
    if (astia::arch::armv7::cpu::read_vector_base() !=
        reinterpret_cast<astia::u32>(__vector_table)) {
        console.write_line("exception: vbar mismatch");
        halt();
    }

    console.write_line("ASTIA ARMV7 VIRT BOOT: EXCEPTION VECTORS");

    if (!astia::arch::armv7::gicv2::initialize(
            static_cast<astia::u32>(info.gic_distributor.base),
            static_cast<astia::u32>(info.gic_cpu_interface.base))) {
        console.write_line("gic: error");
        halt();
    }

    console.write("gic: dist=0x");
    console.write_hex(info.gic_distributor.base, 8);
    console.write(" cpu=0x");
    console.write_hex(info.gic_cpu_interface.base, 8);
    console.write_line("");
    console.write_line("ASTIA ARMV7 VIRT BOOT: GIC READY");

    if (!astia::arch::armv7::timer::install_source(
            astia::plat::armv7_virt::timer_source())) {
        console.write_line("timer: error no platform timer source");
        halt();
    }

    const astia::u32 frequency = astia::arch::armv7::timer::frequency();
    if (frequency == 0) {
        console.write_line("timer: error no platform timer source");
        halt();
    }

    const astia::u32 interval = frequency / (1000u / tick_interval_ms);

    astia::boot::armv7::virt::irq::set_timer_interval(interval);

    console.write("timer: frequency=0x");
    console.write_hex(frequency, 8);
    console.write(" interval=0x");
    console.write_hex(interval, 8);
    console.write_line("");

    // Private interrupts follow one grouping policy: with the Security
    // extensions the Non-secure view only receives Group 1, so the timer PPI
    // joins the SGI path there; without them the group bits are ignored and
    // Group 0 is the path the interface signals as IRQ.
    astia::arch::armv7::gicv2::set_group(
        astia::arch::armv7::gicv2::timer_irq,
        astia::arch::armv7::gicv2::security_extensions());
    astia::arch::armv7::gicv2::set_priority(astia::arch::armv7::gicv2::timer_irq, 0xa0);
    astia::arch::armv7::gicv2::set_target(astia::arch::armv7::gicv2::timer_irq, 0x01);
    astia::arch::armv7::gicv2::enable_interrupt(astia::arch::armv7::gicv2::timer_irq);

    astia::arch::armv7::timer::arm(interval);

    console.write_line("ASTIA ARMV7 VIRT BOOT: TIMER ARMED");

    astia::arch::armv7::cpu::interrupts();

    while (astia::boot::armv7::virt::irq::timer_ticks < proof_ticks) {
        astia::arch::armv7::cpu::halt();
    }

    astia::arch::armv7::cpu::nointerrupts();

    console.write("timer: delivered=0x");
    console.write_hex(astia::boot::armv7::virt::irq::timer_ticks, 8);
    console.write(" count=0x");
    console.write_hex(astia::arch::armv7::timer::count() >> 32, 8);
    console.write_hex(astia::arch::armv7::timer::count() & 0xffffffffu, 8);
    console.write_line("");
    console.write_line("ASTIA ARMV7 VIRT BOOT: TIMER TICK OK");

    // Cooperative scheduler proof: two heap-free contexts ping-pong on their
    // own stacks and return to the boot context.
    astia::boot::armv7::virt::sched::run();

    console.write("sched: runs a=0x");
    console.write_hex(astia::boot::armv7::virt::sched::runs_a(), 8);
    console.write(" b=0x");
    console.write_hex(astia::boot::armv7::virt::sched::runs_b(), 8);
    console.write_line("");
    console.write_line("ASTIA ARMV7 VIRT BOOT: SCHEDULER OK");

    // Hardware floating-point proof: the scheduler switch above pinned
    // distinct VFP files per thread; the signal-context round trip and fork
    // inheritance run here.
    astia::boot::armv7::virt::vfp::run();

    // Synchronous-exception proof: the SVC dispatch must run and RFEIA must
    // return to the instruction after the probe.
    console.write_line("ASTIA ARMV7 VIRT BOOT: SVC PROBE");

    __asm__ volatile("svc #0x42" ::: "memory");

    console.write_line("ASTIA ARMV7 VIRT BOOT: SVC RETURNED");

    // Final stage: drop to unprivileged mode; its exit SVC stops the boot.
    astia::boot::armv7::virt::user::run();
}
