#pragma once

#include <astia/common.hpp>

// Hardware floating-point probes for the ARMv7 bring-up image.
//
// The kernel is compiled soft-float, so the only way to put known values in
// the VFP/NEON file is explicit assembly.  d0 and d16 are caller-saved under
// AAPCS, d8 is callee-saved: a context switch has to preserve all three.
namespace astia::boot::armv7::virt::vfp {
    struct file {
        astia::u64 d0;
        astia::u64 d8;
        astia::u64 d16;
    };

    /// Install `value` into d0/d8/d16, and read the live file back.  Like the
    /// production movers, the d16 half is skipped on VFPv3-D16 cores (the
    /// Allwinner A10), where touching it is an undefined instruction.
    void load(const file& value);
    file read();

    /// True when the core has 32 double registers (MVFR0[19:16] == 1).
    bool has_d32();

    /// True when the live d0/d8/d16 still hold `expected` (d16 only on a
    /// D32 core).
    bool matches(const file& expected);

    /// The two distinct probe files the scheduler threads pin across their
    /// ping-pong switches (0 = thread A, 1 = thread B).
    file scheduler_value(astia::u32 which);

    /// QEMU-booted proof of the signal-context round trip and fork
    /// inheritance.  Prints one marker per check.
    void run();
} // namespace astia::boot::armv7::virt::vfp
