#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// Offer a user data abort to the process layer so it can repair the
    /// fault (lazy stack growth, copy-on-write).  True when the faulting
    /// instruction can be retried.
    bool repair_user_fault(u32 far, bool write);
} // namespace astia::arch
