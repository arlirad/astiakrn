#pragma once

#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/common.hpp>

namespace astia::io {
    /// Per-CPU nesting count for service_ready() calls made from the deferred
    /// readiness list.  The remaining direct callers are synchronous pumps
    /// (filesystem block_on/run_io) that may hold a filesystem lock while they
    /// drive the device queue.
    inline u8 scheduler_service_depth[arch::platform::max_cpu_count]{};

    inline void enter_scheduler_service() {
        const u32 cpu = arch::cpu::current_index();

        if (cpu < arch::platform::max_cpu_count && scheduler_service_depth[cpu] != 0xff)
            ++scheduler_service_depth[cpu];
    }

    inline void leave_scheduler_service() {
        const u32 cpu = arch::cpu::current_index();

        if (cpu < arch::platform::max_cpu_count && scheduler_service_depth[cpu] != 0)
            --scheduler_service_depth[cpu];
    }

    inline bool in_scheduler_service() {
        const u32 cpu = arch::cpu::current_index();

        return cpu < arch::platform::max_cpu_count && scheduler_service_depth[cpu] != 0;
    }

    /// Temporarily hide the scheduler readiness context while an inline
    /// completion resumes a continuation.  Code that continuation reaches
    /// synchronously (a filesystem run_io pump, for example) is a direct pump
    /// and must not inherit the readiness pass's permission to resume any
    /// request inline.
    inline u8 suspend_scheduler_service() {
        const u32 cpu = arch::cpu::current_index();

        if (cpu >= arch::platform::max_cpu_count)
            return 0;

        const u8 saved                = scheduler_service_depth[cpu];
        scheduler_service_depth[cpu]  = 0;

        return saved;
    }

    inline void restore_scheduler_service(u8 saved) {
        const u32 cpu = arch::cpu::current_index();

        if (cpu < arch::platform::max_cpu_count)
            scheduler_service_depth[cpu] = saved;
    }
} // namespace astia::io
