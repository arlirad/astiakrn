#include "exception.hpp"

#include <astia/common.hpp>

#include "emergency_console.hpp"
#include "irq.hpp"
#include "power.hpp"

namespace {
    astia::u32 software_traps = 0;
    astia::u32 last_software_trap = 0;

    astia::u32 read_mmu_register(astia::u32 address) {
        astia::u32 value = 0;

        __asm__ volatile("lda [%1] 0x04, %0"
                         : "=r"(value)
                         : "r"(address)
                         : "memory");

        return value;
    }
} // namespace

namespace astia::boot::sparc::virt::exception {
    u32 software_trap_count() {
        return software_traps;
    }

    u32 last_software_trap_type() {
        return last_software_trap;
    }
} // namespace astia::boot::sparc::virt::exception

// Called from the common trap entry with the return state of the interrupted
// context.  Interrupt traps and software traps return; every other trap is
// fatal for the stage.  The fatal path is deliberately leaf-only so it fits
// in the remaining register windows.
extern "C" void astia_sparc_trap_dispatch(astia::u32 pc, astia::u32 npc,
                                          astia::u32 psr, astia::u32 tbr) {
    const astia::u32 type = (tbr >> 4) & 0xff;

    if (type >= 0x11 && type <= 0x1f) {
        astia::boot::sparc::virt::irq::dispatch(type - 0x10);

        return;
    }

    if (type >= 0x80) {
        // Software trap: record it and resume after the trap instruction.
        software_traps = software_traps + 1;
        last_software_trap = type;

        return;
    }

    namespace emergency = astia::boot::sparc::virt::emergency;

    const astia::u32 sfsr = read_mmu_register(0x300);
    const astia::u32 sfar = read_mmu_register(0x400);

    emergency::put_text("\nASTIA SPARC VIRT BOOT: EXCEPTION type=0x");
    emergency::put_hex(type);
    emergency::put_text("\ntrap: pc=0x");
    emergency::put_hex(pc);
    emergency::put_text(" npc=0x");
    emergency::put_hex(npc);
    emergency::put_text(" psr=0x");
    emergency::put_hex(psr);
    emergency::put_text(" tbr=0x");
    emergency::put_hex(tbr);
    emergency::put_text("\nfault: sfsr=0x");
    emergency::put_hex(sfsr);
    emergency::put_text(" sfar=0x");
    emergency::put_hex(sfar);
    emergency::put_text("\nASTIA SPARC VIRT BOOT: EXCEPTION HALT\n");

    astia::plat::sparc_virt::power::power_down();
}
