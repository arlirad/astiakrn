#pragma once

#include <astia/common.hpp>

namespace astia::arch::test {
    /// Per-thread logical CPU reported by cpu::current_index(), so a host
    /// test can model producers and drainers on distinct CPUs.
    void set_current_cpu(u32 cpu);
    u32  current_cpu();

    /// CPU count reported by platform::online_cpu_count() at the next
    /// resume-queue initialization.
    void set_online_cpu_count(u32 count);
} // namespace astia::arch::test
