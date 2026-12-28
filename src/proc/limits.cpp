#include <astia/atomic.hpp>
#include <astia/resource_limits.hpp>
#include <astia/sysvars.hpp>

#include "limits.hpp"

namespace astia::proc {
    namespace {
        constinit atomic<u32> max_processes_value{resource_limits::policy::process_count};
        constinit atomic<u32> max_threads_value{
            resource_limits::policy::threads_per_process};
    } // namespace

    bool register_process_limit_sysvars() {
        return sysvars::register_u32("proc.max_processes", &max_processes_value, 0644) &&
               sysvars::register_u32("proc.max_threads", &max_threads_value, 0644);
    }

    u32 process_admission_limit() {
        return max_processes_value.load(memory_order::acquire);
    }

    u32 thread_admission_limit() {
        return max_threads_value.load(memory_order::acquire);
    }
} // namespace astia::proc
