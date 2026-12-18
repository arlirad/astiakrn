#pragma once

#include <astia/arch/exception_frame.hpp>
#include <astia/common.hpp>

namespace astia::arch {
    /// Generic name for the ppc64 interrupt-time frame.  A struct (not a
    /// typedef) because <astia/arch/signal.hpp> forward declares it.
    struct interrupt_frame : ppc64::exception_frame {};
} // namespace astia::arch
