#include <astia/fs.hpp>

#include "../src/proc/cwd_context.hpp"
#include "../src/proc/process.hpp"

namespace astia::proc {
    cwd_context::cwd_context() = default;

    process* current_process() {
        return nullptr;
    }

    thread* current_thread() {
        return nullptr;
    }

    void futex_remove_process(process*) {}

    u32 global_thread_admission_limit() {
        return 4096;
    }

    bool try_admit_global_thread() {
        return true;
    }

    void release_global_thread() {}
} // namespace astia::proc

namespace astia::fs {
    open_file::~open_file() = default;
} // namespace astia::fs
