#include <astia/arch/cpu.hpp>
#include <astia/common.hpp>

#include "serial.hpp"

extern "C" void kmain_entry(void* start_info);
extern "C" void astia_sparc64_initialize_page_map();

namespace {
    namespace serial = astia::arch::sparc64::serial;
}

// Generic kernel entry for the sun4u port.  The early bring-up stage owns
// the trap table and MMU; this path hands control to the generic graph.
extern "C" [[noreturn]] void astia_sparc64_early_main() {
    serial::initialize();
    serial::write_line("ASTIA SPARC64 SUN4U GENERIC: enter");

    astia_sparc64_initialize_page_map();

    kmain_entry(nullptr);

    while (true) {
        astia::arch::cpu::halt();
    }
}
