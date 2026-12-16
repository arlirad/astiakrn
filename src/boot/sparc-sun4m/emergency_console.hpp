#pragma once

#include <astia/common.hpp>

#include "board.hpp"

// Direct ttya output for code that runs in a trap window and must not consume
// further register windows.  Every helper is forced inline, so a caller never
// performs a SAVE.
namespace astia::boot::sparc::sun4m::emergency {
    [[gnu::always_inline]] inline volatile astia::u8* register_at(astia::u32 address) {
        return reinterpret_cast<volatile astia::u8*>(static_cast<astia::usz>(address));
    }

    [[gnu::always_inline]] inline void put(char character) {
        constexpr astia::u32 control = astia::plat::sparc_sun4m::escc_ttya_base +
                                       astia::plat::sparc_sun4m::escc_ttya_control;
        constexpr astia::u32 data = astia::plat::sparc_sun4m::escc_ttya_base +
                                    astia::plat::sparc_sun4m::escc_ttya_data;

        while ((*register_at(control) & 0x04) == 0) {
        }

        *register_at(data) = static_cast<astia::u8>(character);
    }

    [[gnu::always_inline]] inline void put_text(const char* text) {
        while (*text != '\0') {
            put(*text++);
        }
    }

    [[gnu::always_inline]] inline void put_hex(astia::u32 value) {
        constexpr char digits[] = "0123456789abcdef";

        for (astia::u32 shift = 28;; shift -= 4) {
            put(digits[(value >> shift) & 0xf]);

            if (shift == 0)
                break;
        }
    }
} // namespace astia::boot::sparc::sun4m::emergency
