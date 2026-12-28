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

    mm::phys_region* open_file::mapping_at(u64 file_offset, u64& region_offset) const {
        region_offset = file_offset;

        if (!_parent)
            return nullptr;

        auto contract = _parent->as_mappable();

        return contract ? contract->mapping_at(file_offset, region_offset) : nullptr;
    }

    file_mode open_file::mode() const {
        return file_mode{};
    }
} // namespace astia::fs
