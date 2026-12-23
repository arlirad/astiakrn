#include "exception_fixup.hpp"

#include <astia/arch/interrupt_frame.hpp>

// The kernel has no extable section: the only asm window that may fault on
// untrusted data is the FXRSTOR in restore_fx(), so its bounds are checked
// directly.  Extend this into a table if a second window ever appears.
namespace astia::arch::x86_64 {
    bool apply_exception_fixup(interrupt_frame& frame) {
        // Only #GP carries a fixup contract, and a ring-3 fault has a signal
        // path of its own; never resume either here.
        if (frame.vector != 13 || (frame.cs & 3) != 0)
            return false;

        const u64 fault_start = reinterpret_cast<u64>(astia_fxrstor_fault_start);
        const u64 fault_end   = reinterpret_cast<u64>(astia_fxrstor_fault_end);

        if (frame.rip < fault_start || frame.rip >= fault_end)
            return false;

        frame.rip = reinterpret_cast<u64>(astia_fxrstor_fixup);

        return true;
    }
} // namespace astia::arch::x86_64
