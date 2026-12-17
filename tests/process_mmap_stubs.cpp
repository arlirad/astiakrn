#include <astia/fs.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/pinned_buffer.hpp>

#include "../src/proc/cwd_context.hpp"
#include "../src/proc/fd_table.hpp"

namespace astia::core {
    void cancel_resume(std::coroutine_handle<>, u64) {}
} // namespace astia::core

namespace astia::proc {
    cwd_context::cwd_context() = default;

    mm::shptr<fs::open_file> fd_table::get(fd_t) const {
        return {};
    }
} // namespace astia::proc

namespace astia::fs {
    core::task<i64> open_file::read(span<u8>, u64, core::cltoken) {
        co_return -EBADF;
    }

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
