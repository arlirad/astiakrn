#include <astia/arch/entropy.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>

#include "time.hpp"

namespace astia::sys {
    namespace {
        core::task<void> step_realtime(init::context&) {
            u64 stamp = 0;

            // No RTC (AArch64, or an unreadable CMOS): keep the fallback epoch
            // rather than reporting 1970 to every caller.
            if (arch::wall_clock(stamp)) {
                set_realtime_epoch(static_cast<i64>(stamp));

                astia::log::context<"sys">::info("realtime epoch=%lld",
                                                 static_cast<long long>(stamp));
            }

            co_return astia::error_t::enone;
        }
    } // namespace
} // namespace astia::sys

ASTIA_INIT_STEP(subsystems, realtime, astia::sys::step_realtime)
