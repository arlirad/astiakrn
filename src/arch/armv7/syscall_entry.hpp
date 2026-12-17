#pragma once

#include <astia/arch/exception_frame.hpp>

// User SVC entry for the ARMv7 port.  The vector stub saved the frame; this
// layer applies the frozen userspace ABI (svc #0, call number in r7,
// arguments in r0-r5, result in r0) on top of the generic astia::sys path.
namespace astia::arch::armv7 {
    /// Dispatch a user-mode SVC through astia_syscall_dispatch and rewrite the
    /// frame with its result (or -errno).  Returns false when the generic sys
    /// path is not linked, leaving the frame untouched so the bring-up image
    /// can keep its own SVC proof.
    bool handle_user_svc(exception_frame& frame);
} // namespace astia::arch::armv7
