#pragma once

#include <astia/boot/sparc/sun4m.hpp>
#include <astia/common.hpp>

// Secondary-CPU bring-up for the sun4m port.  SMP is out of scope until the
// first user process runs on the boot CPU (docs/sparc-sun4m-roadmap.md), so
// this only reports the boot CPU online.
namespace astia::boot::sparc::sun4m::smp {
    inline constexpr u32 max_cpus = 1;

    struct cpu_result {
        u32  cpu_index = 0;
        bool online    = false;
    };

    /// Report the single boot CPU.  Returns false only when the caller has no
    /// room for the result.
    bool start(const boot_info& info, cpu_result* results, u32 capacity, u32& online);
} // namespace astia::boot::sparc::sun4m::smp
