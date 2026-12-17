#include "exception.hpp"

#include <astia/common.hpp>

#include "emergency_console.hpp"
#include "irq.hpp"
#include "power.hpp"

namespace {
    astia::u32 software_traps     = 0;
    astia::u32 last_software_trap = 0;

    astia::u32 read_mmu_register(astia::u32 address) {
        astia::u32 value = 0;

        __asm__ volatile("lda [%1] 0x04, %0" : "=r"(value) : "r"(address) : "memory");

        return value;
    }
} // namespace

namespace astia::boot::sparc::sun4m::exception {
    u32 software_trap_count() {
        return software_traps;
    }

    u32 last_software_trap_type() {
        return last_software_trap;
    }
} // namespace astia::boot::sparc::sun4m::exception

// Called from the common trap entry with the return state of the interrupted
// context.  Interrupt traps and software traps return; every other trap is
// fatal for the stage.  The fatal path is deliberately leaf-only so it fits
// in the remaining register windows.
//
// The generic kernel graph provides astia_sparc_timer_tick() to account a
// Slavio timer interrupt; the bring-up image leaves the weak reference null
// and keeps its proof-only behaviour.
extern "C" void astia_sparc_timer_tick(void) __attribute__((weak));

extern "C" void astia_sparc_trap_dispatch(astia::u32 pc, astia::u32 npc, astia::u32 psr,
                                          astia::u32 tbr, astia::u32 syscall_number) {
    const astia::u32 type = (tbr >> 4) & 0xff;

    if (type >= 0x11 && type <= 0x1f) {
        astia::boot::sparc::sun4m::irq::dispatch(type - 0x10);

        if (type == 0x1a && astia_sparc_timer_tick != nullptr)
            astia_sparc_timer_tick();

        return;
    }

    if (type == 0x90) {
        // First ring-3 syscall proof: report the number and stop.
        namespace emergency = astia::boot::sparc::sun4m::emergency;

        emergency::put_text("\nASTIA SPARC SUN4M BOOT: USER SYSCALL nr=0x");
        emergency::put_hex(syscall_number);
        emergency::put_text("\nASTIA SPARC SUN4M BOOT: USER MODE OK\n");

        astia::plat::sparc_sun4m::power::power_down();
    }

    if (type >= 0x80) {
        // Software trap: record it and resume after the trap instruction.
        software_traps     = software_traps + 1;
        last_software_trap = type;

        return;
    }

    namespace emergency = astia::boot::sparc::sun4m::emergency;

    const astia::u32 sfsr = read_mmu_register(0x300);
    const astia::u32 sfar = read_mmu_register(0x400);

    emergency::put_text("\nASTIA SPARC SUN4M BOOT: EXCEPTION type=0x");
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
    emergency::put_text("\nASTIA SPARC SUN4M BOOT: EXCEPTION HALT\n");

    astia::plat::sparc_sun4m::power::power_down();
}
