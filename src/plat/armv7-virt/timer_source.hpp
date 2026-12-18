#pragma once

#include <astia/arch/timer_source.hpp>

// ARM generic-timer source of the QEMU `virt` machine (Cortex-A15).  The A10's
// Cortex-A8 has no generic timer; a platform without one supplies its own
// descriptor to astia::arch::armv7::timer::install_source() instead.
namespace astia::plat::armv7_virt {
    /// CNTFRQ frequency, CNTPCT counter and a CNTP_TVAL/CNTP_CTL one-shot.
    /// Zeroed (frequency 0, null counter) when the core implements no
    /// generic timer, so the arch rejects it instead of faulting.
    astia::arch::timers::timer_source timer_source();
} // namespace astia::plat::armv7_virt
