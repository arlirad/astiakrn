#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    struct interrupt_frame;
} // namespace astia::arch

extern "C" {
/// Bounds of the instruction window whose faults are recoverable, and the
/// label the #GP dispatch resumes at.  Defined by the guarded asm in
/// src/arch/x86_64/cpu/context.cpp.
extern char astia_fxrstor_fault_start[];
extern char astia_fxrstor_fault_end[];
extern char astia_fxrstor_fixup[];
} // extern "C"

namespace astia::arch::x86_64 {
    /// Kernel-mode #GP recovery: when a ring-0 fault's RIP falls inside a
    /// registered guarded window, resume at the window's fixup label instead
    /// of panicking.  Ring-3 faults are always left to the signal path.
    /// True = the frame was rewritten and the fault is handled.
    bool apply_exception_fixup(interrupt_frame& frame);
} // namespace astia::arch::x86_64
