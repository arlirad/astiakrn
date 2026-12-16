#include <astia/common.hpp>

#include "emergency_console.hpp"
#include "irq.hpp"
#include "power.hpp"

// Called from the common trap entry with the return state of the interrupted
// context.  Interrupt traps return; every other trap is fatal for the stage.
// The trap entry spilled the register ring, so this function may use normal
// C, but the fatal path below is deliberately leaf-only.
extern "C" void astia_sparc_trap_dispatch(astia::u32 pc, astia::u32 npc,
                                          astia::u32 psr, astia::u32 tbr) {
    const astia::u32 type = (tbr >> 4) & 0xff;

    if (type >= 0x11 && type <= 0x1f) {
        astia::boot::sparc::virt::irq::dispatch(type - 0x10);

        return;
    }

    namespace emergency = astia::boot::sparc::virt::emergency;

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
    emergency::put_text("\nASTIA SPARC VIRT BOOT: EXCEPTION HALT\n");

    astia::plat::sparc_virt::power::power_down();
}
