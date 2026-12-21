#include <astia/boot/sparc/sun4m.hpp>
#include <astia/common.hpp>
#include <astia/core/endian.hpp>

#include "arch/sparc/intc.hpp"
#include "arch/sparc/power.hpp"
#include "arch/sparc/timer.hpp"
#include "board.hpp"
#include "console.hpp"
#include "cpu.hpp"
#include "exception.hpp"
#include "handoff.hpp"
#include "irq.hpp"
#include "mmu.hpp"

namespace {
    using namespace astia::boot::sparc::sun4m;
    namespace platform = astia::plat::sparc_sun4m;
    namespace console  = astia::boot::sparc::sun4m::console;

    constexpr astia::u32 romvec_putchar_offset = 0x54;

    /// Five timer interrupts prove a periodic IRQ path.
    constexpr astia::u32 proof_ticks = 5;

    /// Upper bound on the interrupt wait; QEMU delivers five 10 ms ticks in
    /// far less than this even when the boot is otherwise idle.
    constexpr astia::u32 spin_limit = 200000000;

    [[noreturn]] void halt() {
        while (true) {
            astia::arch::sparc::cpu::disable_interrupts();
        }
    }

    astia::u32 firmware_putchar(astia::u32 romvec) {
        return astia::core::be<astia::u32>::load(reinterpret_cast<const void*>(
            static_cast<astia::usz>(romvec + romvec_putchar_offset)));
    }

    /// End of the usable RAM described by the handoff, for the identity map.
    astia::u32 ram_limit(const boot_info& info) {
        astia::u32 limit = 0;

        for (astia::u32 index = 0; index < info.memory_count; ++index) {
            const astia::u32 end = info.memory[index].base + info.memory[index].size;
            if (end > limit)
                limit = end;
        }

        return limit;
    }

    bool wait_for_timer_ticks(astia::u32 ticks) {
        for (astia::u32 spins = 0; spins < spin_limit; ++spins) {
            if (irq::timer_ticks() >= ticks)
                return true;
        }

        return irq::timer_ticks() >= ticks;
    }
} // namespace

extern "C" void astia_sparc_early_main(astia::u32 romvec, astia::u32 debug_vector) {
    if (romvec == 0 || (romvec & 3) != 0 || romvec < platform::prom_client_base ||
        (romvec - platform::prom_client_base) >= platform::prom_client_window)
        halt();

    console::use_firmware(firmware_putchar(romvec));

    console::write_line("ASTIA SPARC SUN4M BOOT: EARLY STAGE");

    console::write("entry: romvec=0x");
    console::write_hex(romvec, 8);
    console::write(" debug=0x");
    console::write_hex(debug_vector, 8);
    console::write(" psr=0x");
    console::write_hex(astia::arch::sparc::cpu::read_psr(), 8);
    console::write(" tbr=0x");
    console::write_hex(astia::arch::sparc::cpu::read_tbr(), 8);
    console::write(" wim=0x");
    console::write_hex(astia::arch::sparc::cpu::read_wim(), 8);
    console::write_line("");

    boot_info            info{};
    const handoff::error parse_error = handoff::parse(romvec, info);

    if (parse_error != handoff::error::none) {
        console::write("handoff: error=");
        console::write_line(handoff::describe(parse_error));
        halt();
    }

    console::write("handoff: magic=0x");
    console::write_hex(info.magic, 8);
    console::write(" version=0x");
    console::write_hex(info.rom_version, 8);
    console::write(" printrev=0x");
    console::write_hex(info.print_revision, 8);
    console::write(" root=0x");
    console::write_hex(info.root_node, 8);
    console::write_line("");

    for (astia::u32 index = 0; index < info.memory_count; ++index) {
        console::write("memory: base=0x");
        console::write_hex(info.memory[index].base, 8);
        console::write(" size=0x");
        console::write_hex(info.memory[index].size, 8);
        console::write_line("");
    }

    console::write("console: prom=0x");
    console::write_hex(info.console_prom_address, 8);
    console::write(" base=0x");
    console::write_hex(info.console_base, 8);
    console::write(" clock=0x");
    console::write_hex(info.cpu_clock_hz, 8);
    console::write_line("");

    console::write("slavio: timer=0x");
    console::write_hex(info.timer_base, 8);
    console::write(" intcpu=0x");
    console::write_hex(info.interrupt_cpu_base, 8);
    console::write(" intmaster=0x");
    console::write_hex(info.interrupt_master_base, 8);
    console::write_line("");

    console::write_line("ASTIA SPARC SUN4M BOOT: HANDOFF OK");

    if (!astia::arch::sparc::mmu::enable_identity(ram_limit(info), platform::obio_base,
                                                  platform::obio_base +
                                                      platform::obio_window)) {
        console::write_line("mmu: error");
        halt();
    }

    console::use_escc(info.console_base);

    console::write_line("ASTIA SPARC SUN4M BOOT: MMU ON");
    console::write("mmu: control=0x");
    console::write_hex(astia::arch::sparc::mmu::read_control(), 8);
    console::write(" context=0x");
    console::write_hex(astia::arch::sparc::mmu::read_context(), 8);
    console::write_line("");

    console::write_line("ASTIA SPARC SUN4M BOOT: TRAPS READY");
    console::write("traps: tbr=0x");
    console::write_hex(astia::arch::sparc::cpu::read_tbr(), 8);
    console::write(" wim=0x");
    console::write_hex(astia::arch::sparc::cpu::read_wim(), 8);
    console::write_line("");

    irq::start_timer(proof_ticks);
    console::write_line("ASTIA SPARC SUN4M BOOT: TIMER ARMED");

    astia::arch::sparc::cpu::enable_interrupts();

    const bool delivered = wait_for_timer_ticks(proof_ticks);

    astia::arch::sparc::cpu::disable_interrupts();
    irq::stop_timer();

    console::write("timer: delivered=0x");
    console::write_hex(irq::timer_ticks(), 8);
    console::write_line("");

    if (!delivered) {
        console::write_line("ASTIA SPARC SUN4M BOOT: TIMER TICK FAILED");
        halt();
    }

    console::write_line("ASTIA SPARC SUN4M BOOT: TIMER TICK OK");

    // Software-trap proof: the trap table entry records the type and
    // resumes after the trap instruction.
    console::write_line("ASTIA SPARC SUN4M BOOT: TRAP PROBE");
    __asm__ volatile("ta 0x42" ::: "memory");
    console::write("probe: traps=0x");
    console::write_hex(exception::software_trap_count(), 8);
    console::write(" last=0x");
    console::write_hex(exception::last_software_trap_type(), 8);
    console::write_line("");
    console::write_line("ASTIA SPARC SUN4M BOOT: TRAP RETURNED");

    // MMU fault proof: an address outside every mapped region must be
    // rejected by the SRMMU and reported with its fault registers.
    console::write_line("ASTIA SPARC SUN4M BOOT: FAULT PROBE");

    const auto* unmapped =
        reinterpret_cast<const volatile astia::u32*>(static_cast<astia::usz>(0x40000000));

    (void) *unmapped;

    halt();
}
