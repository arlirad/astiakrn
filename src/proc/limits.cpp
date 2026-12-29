#include "limits.hpp"

#include <astia/atomic.hpp>
#include <astia/resource_limits.hpp>
#include <astia/sysvars.hpp>

namespace astia::proc {
    namespace {
        inline constexpr u32 default_max_processes           = 1024;
        inline constexpr u32 default_max_threads             = 4096;
        inline constexpr u32 default_max_threads_per_process = 256;

        constinit atomic<u32> max_processes_value{default_max_processes};
        constinit atomic<u32> max_threads_value{default_max_threads};
        constinit atomic<u32> max_threads_per_process_value{
            default_max_threads_per_process};
        constinit atomic<u32> live_thread_count_value{0};
    } // namespace

    bool register_process_limit_sysvars() {
        return sysvars::register_u32("proc.max_processes", &max_processes_value, 0644) &&
               sysvars::register_u32("proc.max_threads", &max_threads_value, 0644) &&
               sysvars::register_u32("proc.max_threads_per_process",
                                     &max_threads_per_process_value, 0644);
    }

    u32 process_admission_limit() {
        return max_processes_value.load(memory_order::acquire);
    }

    u32 thread_admission_limit() {
        return max_threads_per_process_value.load(memory_order::acquire);
    }

    u32 global_thread_admission_limit() {
        return max_threads_value.load(memory_order::acquire);
    }

    bool try_admit_global_thread() {
        u32 count = live_thread_count_value.load(memory_order::acquire);

        while (count < global_thread_admission_limit()) {
            if (live_thread_count_value.compare_exchange_weak(
                    count, count + 1, memory_order::acq_rel, memory_order::acquire))
                return true;
        }

        return false;
    }

    void release_global_thread() {
        u32 count = live_thread_count_value.load(memory_order::acquire);

        while (count != 0) {
            if (live_thread_count_value.compare_exchange_weak(
                    count, count - 1, memory_order::acq_rel, memory_order::acquire))
                return;
        }
    }
} // namespace astia::proc
