#include <astia/common.hpp>

#include "console.hpp"

// First ppc64 pseries milestone: prove the SLOF handoff and the PAPR virtual
// terminal.  Later milestones add the DTB interpretation, the hash-MMU
// identity map, exception vectors and the decrementer proof.

namespace {
    using astia::u64;
    using astia::plat::pseries::console;

    [[noreturn]] void halt() {
        while (true) {
            // HMT_LOW: park the thread at low priority without needing a
            // wakeup source.  The smoke runner treats the QEMU timeout as the
            // expected exit after the final marker.
            asm volatile("or 1,1,1");
        }
    }
} // namespace

extern "C" [[noreturn]] void astia_ppc64_early_main(u64 handoff_r3, u64 handoff_r4,
                                                    u64 handoff_r5, u64 handoff_r6,
                                                    u64 handoff_r7) {
    const console output{0};

    output.write_line("");
    output.write_line("ASTIA PPC64 PSERIES BOOT: EARLY STAGE");
    output.write("handoff: r3=");
    output.write_hex(handoff_r3, 16);
    output.write(" r4=");
    output.write_hex(handoff_r4, 16);
    output.write(" r5=");
    output.write_hex(handoff_r5, 16);
    output.write(" r6=");
    output.write_hex(handoff_r6, 16);
    output.write(" r7=");
    output.write_hex(handoff_r7, 16);
    output.write_line("");
    output.write_line("ASTIA PPC64 PSERIES BOOT: HVC CONSOLE OK");

    halt();
}
