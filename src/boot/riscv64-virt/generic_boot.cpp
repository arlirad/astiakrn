#include <astia/common.hpp>

#include "csr.hpp"

// Generic RISC-V entry: OpenSBI hands over in S-mode with a0 = hart id and
// a1 = DTB.  The bring-up stage owns its own richer entry in early_main.cpp;
// this one will prepare the kernel page map and boot info, then enter the
// generic kernel.
extern "C" [[noreturn]] void astia_riscv64_early_main(astia::u64 hart_id,
                                                     astia::u64 dtb_hint) {
    (void) hart_id;
    (void) dtb_hint;

    while (true) {
        astia::arch::riscv64::csr::wait_for_interrupt();
    }
}
