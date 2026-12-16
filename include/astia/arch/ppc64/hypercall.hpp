#pragma once

#include <astia/common.hpp>

// The PowerPC hypervisor-call instruction (`sc 1`).  On pseries SLOF forwards
// it to the hypervisor while the firmware vectors are installed.  PAPR
// opcodes live with the platform code; this is only the instruction ABI.
namespace astia::arch::ppc64 {
    /// Invoke `sc 1` with four arguments.  Returns r3.
    u64 hypercall(u64 opcode, u64 argument1 = 0, u64 argument2 = 0,
                  u64 argument3 = 0, u64 argument4 = 0);
} // namespace astia::arch::ppc64
