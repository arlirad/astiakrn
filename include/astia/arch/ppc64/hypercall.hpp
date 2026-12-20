#pragma once

#include <astia/common.hpp>

// The PowerPC hypervisor-call instruction (`sc 1`).  On pseries SLOF forwards
// it to the hypervisor while the firmware vectors are installed.  PAPR
// opcodes live with the platform code; this is only the instruction ABI.
namespace astia::arch::ppc64 {
    /// Invoke `sc 1` with four arguments.  Returns r3.
    u64 hypercall(u64 opcode, u64 argument1 = 0, u64 argument2 = 0, u64 argument3 = 0,
                  u64 argument4 = 0);

    /// H_READ with the four-entry flag: read four HPTE pairs into `output`
    /// (v0, r0, v1, r1, ...).  Returns the hcall status.
    u64 hypercall_read4(u64 hpte_group, u64 output[8]);

    /// H_ENTER into `hpte_group`.  Returns the hcall status and, on success,
    /// the HPTE index the hypervisor assigned in `index` (PAPR returns it in
    /// r4).  The caller owns that slot and must H_REMOVE it.
    u64 hypercall_enter(u64 hpte_group, u64 hpte_v, u64 hpte_r, u64& index);
} // namespace astia::arch::ppc64
