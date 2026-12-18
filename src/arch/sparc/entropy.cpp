#include <astia/arch/entropy.hpp>

#include "board.hpp"
#include "timer.hpp"

// sun4m has no hardware random source.  The Slavio system counter is exposed
// as the cycle counter, which the CSPRNG only mixes as weak material; the pool
// therefore stays unseeded (EAGAIN) until a real source exists.  A wall clock
// is not readable from the stage either.
namespace astia::arch {
    u32 hardware_random(u64* words, u32 capacity) {
        (void) words;
        (void) capacity;

        return 0;
    }

    u64 cycle_counter() {
        return astia::plat::sparc_sun4m::timer::read_counter(
            astia::plat::sparc_sun4m::system_timer_base);
    }

    bool wall_clock(u64& stamp) {
        (void) stamp;

        return false;
    }

    bool set_wall_clock(u64 stamp) {
        (void) stamp;

        return false;
    }
} // namespace astia::arch
