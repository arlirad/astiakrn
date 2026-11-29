#include <astia/fs/file.hpp>
#include <astia/fs/ready.hpp>

#include "../sys/aio.hpp"

namespace astia::fs {
    __attribute__((retain)) void notify_ready(file* value) {
        if (value != nullptr)
            sys::io_device_ready_context(value);
    }
} // namespace astia::fs
