#include "limits.hpp"

#include <astia/atomic.hpp>
#include <astia/resource_limits.hpp>
#include <astia/sysvars.hpp>

namespace astia::proc {
    namespace {
        inline constexpr u32 default_max_processes           = 1024;
        inline constexpr u32 default_max_threads_per_process = 256;

        constinit atomic<u32> max_processes_value{default_max_processes};
        constinit atomic<u32> max_threads_value{default_max_threads_per_process};
    } // namespace

    bool register_process_limit_sysvars() {
        return sysvars::register_u32("proc.max_processes", &max_processes_value, 0644) &&
               sysvars::register_u32("proc.max_threads_per_process", &max_threads_value,
                                     0644);
    }

    u32 process_admission_limit() {
        return max_processes_value.load(memory_order::acquire);
    }

    u32 thread_admission_limit() {
        return max_threads_value.load(memory_order::acquire);
    }
} // namespace astia::proc
