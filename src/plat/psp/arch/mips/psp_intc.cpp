#include "psp_intc.hpp"

#include "board.hpp"

namespace astia::plat::psp::intc {
    namespace {
        // Bank 0 is lines 0-31, bank 1 lines 32-63 (jpcsp folds the third
        // bank's bits into the second).
        u32 bank_offset(u32 line) {
            return line < 32 ? 0x00u : 0x10u;
        }
    } // namespace

    void set_enabled(u32 line, bool enabled) {
        if (line >= line_count)
            return;

        const u32 address = intc_base + bank_offset(line) + intc_enable0;
        const u32 bit     = 1u << (line & 31);
        const u32 value   = read32(address);

        write32(address, enabled ? value | bit : value & ~bit);
    }

    bool enabled(u32 line) {
        if (line >= line_count)
            return false;

        return (read32(intc_base + bank_offset(line) + intc_enable0) &
                (1u << (line & 31))) != 0;
    }

    u32 next_pending() {
        for (u32 bank = 0; bank < 2; ++bank) {
            const u32 pending = read32(intc_base + bank * 0x10u + intc_pending0);

            if (pending != 0)
                return bank * 32 + static_cast<u32>(__builtin_ctz(pending));
        }

        return line_count;
    }
} // namespace astia::plat::psp::intc
