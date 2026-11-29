#include <astia/fs.hpp>

#include "../src/proc/cwd_context.hpp"
#include "../src/proc/process.hpp"

namespace astia::core {
    void cancel_resume(std::coroutine_handle<>, u64) {}
} // namespace astia::core

namespace astia::proc {
    cwd_context::cwd_context() = default;

    process* current_process() {
        return nullptr;
    }

    thread* current_thread() {
        return nullptr;
    }

    void futex_remove_process(process*) {}
} // namespace astia::proc

namespace astia::fs {
    open_file::~open_file() = default;
} // namespace astia::fs
