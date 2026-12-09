#pragma once

#include <astia/common.hpp>
#include <astia/core/task.hpp>

namespace astia::module {
    core::task<i64> read_registered(const char* path, void* buffer, u32 length,
                                    u64 offset);
    core::task<i64> write_registered(const char* path, const void* buffer, u32 length,
                                     u64 offset);

    int callback_context();

    /// Permanently mark the calling module non-unloadable. Only valid while
    /// the module owns its entrypoint context.
    bool make_resident();
} // namespace astia::module
