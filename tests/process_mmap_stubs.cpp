#include <astia/fs.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/pinned_buffer.hpp>
#include <astia/resource_limits.hpp>

#include "../src/proc/cwd_context.hpp"

namespace astia::proc {
    cwd_context::cwd_context() = default;

    u32 thread_admission_limit() {
        return resource_limits::policy::threads_per_process;
    }
} // namespace astia::proc

namespace astia::dev {
    mm::shptr<fs::open_file> open_console(u32) {
        return {};
    }
} // namespace astia::dev

namespace astia::fs {
    long open_file::size() const {
        return -EBADF;
    }

    long open_file::accessed() const {
        return 0;
    }

    mm::phys_region* open_file::mapping() const {
        return nullptr;
    }

    file_mode open_file::mode() const {
        return file_mode{};
    }
} // namespace astia::fs
