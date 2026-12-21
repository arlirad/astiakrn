#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/common.hpp>
#include <astia/log.hpp>

using logs = astia::log::context<"boot">::child<"sparc">;

#include "cpu.hpp"
#include "early_boot.hpp"

extern "C" void kmain_entry(void* start_info);

// SPARC V8 early entry from arch/sparc/start.S.  The stage parses the Sun
// romvec handoff, installs the SRMMU identity map and the ESCC console, then
// enters the generic kernel with the boot info published by early_boot.
extern "C" [[noreturn]] void astia_sparc_early_main(astia::u32 romvec,
                                                    astia::u32 debug_vector) {
    if (astia::boot::sparc::sun4m::early::prepare(romvec, debug_vector))
        kmain_entry(nullptr);

    logs::error("sparc early boot failed romvec=%x", romvec);
    astia::log::flush();

    while (true) {
        astia::arch::sparc::cpu::disable_interrupts();
    }
}

// First entry of a fresh kernel context (arch/sparc/context.S jumps here).
extern "C" void astia_sparc_context_start(void (*function)(void*), void* argument) {
    if (function != nullptr)
        function(argument);
}

extern "C" [[noreturn]] void astia_sparc_context_returned() {
    while (true) {
        astia::arch::cpu::halt();
    }
}
