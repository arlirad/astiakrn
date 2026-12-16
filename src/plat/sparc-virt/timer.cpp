#include "timer.hpp"

#include "board.hpp"

namespace astia::plat::sparc_virt::timer {
    namespace {
        volatile u32* register_at(u32 base, u32 offset) {
            return reinterpret_cast<volatile u32*>(static_cast<usz>(base + offset));
        }
    } // namespace

    void set_limit(u32 base, u32 limit) {
        *register_at(base, limit_offset) = limit & limit_mask;
    }

    u32 read_limit(u32 base) {
        return *register_at(base, limit_offset);
    }

    u32 read_counter(u32 base) {
        return *register_at(base, counter_offset);
    }

    u32 read_status(u32 base) {
        return *register_at(base, status_offset);
    }

    u32 read_mode(u32 base) {
        return *register_at(base, mode_offset);
    }

    u32 limit_for_milliseconds(u32 milliseconds) {
        // One counter period is 500 ns, and the counter advances by
        // 2^timer_period_shift per period.
        const u32 periods = milliseconds * 1000000u / timer_period_ns;

        return (periods & limit_mask) << timer_period_shift;
    }
} // namespace astia::plat::sparc_virt::timer
