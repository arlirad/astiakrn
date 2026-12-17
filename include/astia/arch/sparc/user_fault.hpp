#pragma once

#include <astia/arch/interrupt_frame.hpp>
#include <astia/common.hpp>

namespace astia::arch {
    /// Offer a ring-3 fault to the process layer's registered hooks.
    ///
    /// `offer_user_fault` is the fault repair offer (copy-on-write, lazy
    /// stack) and `offer_user_fault_signal` turns an unrepairable fault into
    /// a signal.  Both return true when the fault was handled and the trap
    /// must return to the interrupted context.
    ///
    /// Implemented by the generic kernel's SPARC support.  The bring-up stage
    /// does not link it; the trap dispatcher declares both weak and treats a
    /// missing definition as "no process layer".
    bool offer_user_fault(u64 addr, bool write);
    bool offer_user_fault_signal(interrupt_frame* frame, u64 addr, u64 error);
} // namespace astia::arch
