#include <astia/common.hpp>

#include "board.hpp"
#include "power.hpp"

namespace {
    using astia::u32;

    // Direct ttya access: this reporter must be leaf-only so it can run in a
    // trap window without needing register-window spills.
    constexpr u32 escc_control = astia::plat::sparc_virt::escc_ttya_base +
                                 astia::plat::sparc_virt::escc_ttya_control;
    constexpr u32 escc_data = astia::plat::sparc_virt::escc_ttya_base +
                              astia::plat::sparc_virt::escc_ttya_data;

    volatile astia::u8* register_at(u32 address) {
        return reinterpret_cast<volatile astia::u8*>(static_cast<astia::usz>(address));
    }

    void put(char character) {
        while ((*register_at(escc_control) & 0x04) == 0) {
        }

        *register_at(escc_data) = static_cast<astia::u8>(character);
    }

    void put_text(const char* text) {
        while (*text != '\0') {
            put(*text++);
        }
    }

    void put_hex(u32 value) {
        constexpr char digits[] = "0123456789abcdef";

        for (u32 shift = 28;; shift -= 4) {
            put(digits[(value >> shift) & 0xf]);

            if (shift == 0) break;
        }
    }
} // namespace

// Called from the common trap entry with the return state of the interrupted
// context.  Interrupt traps have their own leaf-only entry and never reach
// here; every trap that does is fatal for the stage.
extern "C" void astia_sparc_trap_dispatch(astia::u32 pc, astia::u32 npc,
                                          astia::u32 psr, astia::u32 tbr) {
    const u32 type = (tbr >> 4) & 0xff;

    put_text("\nASTIA SPARC VIRT BOOT: EXCEPTION type=0x");
    put_hex(type);
    put_text("\ntrap: pc=0x");
    put_hex(pc);
    put_text(" npc=0x");
    put_hex(npc);
    put_text(" psr=0x");
    put_hex(psr);
    put_text(" tbr=0x");
    put_hex(tbr);
    put_text("\nASTIA SPARC VIRT BOOT: EXCEPTION HALT\n");

    astia::plat::sparc_virt::power::power_down();
}
