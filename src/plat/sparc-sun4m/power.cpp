#include "power.hpp"

#include "board.hpp"

namespace astia::plat::sparc_sun4m::power {
    [[noreturn]] void power_down() {
        auto* control = reinterpret_cast<volatile u8*>(static_cast<usz>(powerdown_base));

        *control = power_off;

        while (true) {
            __asm__ volatile("nop");
        }
    }
} // namespace astia::plat::sparc_sun4m::power
