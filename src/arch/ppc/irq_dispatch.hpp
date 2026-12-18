#pragma once

#include <astia/common.hpp>

// Platform interrupt controller -> generic IRQ line bridge.  A controller
// handler (the MPIC external input) acknowledges its source, turns it into a
// line number and calls this to run the line's owner and shared callbacks.
namespace astia::arch {
    /// Run the registered owner and callbacks of one platform IRQ line.
    /// Returns false when the line is masked or has nothing registered.
    bool dispatch_irq_handler(u8 irq);
} // namespace astia::arch
