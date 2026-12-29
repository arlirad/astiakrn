#include <astia/resource_limits.hpp>
#include <astia/sysvars.hpp>

#include "../src/proc/limits.hpp"
#include "support/test.hpp"

ASTIA_TEST(process_limit_sysvars_publish_policy_defaults) {
    ASTIA_CHECK(astia::proc::register_process_limit_sysvars());

    const auto processes           = astia::sysvars::find("proc.max_processes");
    const auto threads             = astia::sysvars::find("proc.max_threads");
    const auto threads_per_process = astia::sysvars::find("proc.max_threads_per_process");

    ASTIA_CHECK(processes);
    ASTIA_CHECK(threads);
    ASTIA_CHECK(threads_per_process);
    ASTIA_CHECK(processes.value.type == astia::sysvars::kind::u32);
    ASTIA_CHECK(threads.value.type == astia::sysvars::kind::u32);
    ASTIA_CHECK(threads_per_process.value.type == astia::sysvars::kind::u32);
    ASTIA_CHECK(processes.value.mode == 0644);
    ASTIA_CHECK(threads.value.mode == 0644);
    ASTIA_CHECK(threads_per_process.value.mode == 0644);
    ASTIA_CHECK(processes.value.uid == 0);
    ASTIA_CHECK(processes.value.gid == 0);
    ASTIA_CHECK(threads.value.uid == 0);
    ASTIA_CHECK(threads.value.gid == 0);
    ASTIA_CHECK(threads_per_process.value.uid == 0);
    ASTIA_CHECK(threads_per_process.value.gid == 0);

    astia::u64 value = 0;

    ASTIA_CHECK(astia::sysvars::load(processes.value, value));
    ASTIA_CHECK(value == 1024);
    ASTIA_CHECK(astia::sysvars::load(threads.value, value));
    ASTIA_CHECK(value == 4096);
    ASTIA_CHECK(astia::sysvars::load(threads_per_process.value, value));
    ASTIA_CHECK(value == 256);

    ASTIA_CHECK(astia::sysvars::store(processes.value, 2048));
    ASTIA_CHECK(astia::proc::process_admission_limit() == 2048);
    ASTIA_CHECK(astia::sysvars::store(threads.value, 8192));
    ASTIA_CHECK(astia::proc::global_thread_admission_limit() == 8192);
    ASTIA_CHECK(astia::proc::thread_admission_limit() == 256);
    ASTIA_CHECK(astia::sysvars::load(threads_per_process.value, value));
    ASTIA_CHECK(value == 256);
    ASTIA_CHECK(astia::sysvars::store(threads_per_process.value, 4096));
    ASTIA_CHECK(astia::proc::thread_admission_limit() == 4096);
    ASTIA_CHECK(astia::sysvars::load(threads.value, value));
    ASTIA_CHECK(value == 8192);
}
