#include <astia/fs/namespace.hpp>

namespace astia::fs {
    core::task<long> node_info(const char*, node_metadata&, core::cltoken) {
        co_return -ENOENT;
    }
} // namespace astia::fs
