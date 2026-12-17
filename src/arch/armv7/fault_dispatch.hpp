#pragma once

#include <astia/arch/exception_frame.hpp>
#include <astia/common.hpp>

namespace astia::arch {
    /// Offer a user data abort to the process layer so it can repair the
    /// fault (lazy stack growth, copy-on-write).  True when the faulting
    /// instruction can be retried.
    bool repair_user_fault(u32 far, bool write);

    /// Offer an unrepairable user fault to the process layer's signal hook.
    /// `address` is the faulting virtual address and `status` the fault
    /// status register contents (DFSR/IFSR, or zero for an undefined
    /// instruction).  The frame is rewritten in place when a handler frame
    /// is installed; true means the stub may return through RFEIA.
    bool deliver_user_fault(armv7::exception_frame& frame, u32 address, u32 status);
} // namespace astia::arch
