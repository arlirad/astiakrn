#pragma once

#include <astia/api/aio.h>
#include <astia/core/cancellation.hpp>
#include <astia/core/task.hpp>
#include <astia/fs/file.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::fs {
    /// Async factory for one (address family, socket type) pair.  Modules
    /// register one instance; socket() looks it up without knowing the
    /// concrete datagram/stream implementation.
    class socketer {
        public:
        virtual ~socketer() = default;

        virtual u16 family() const = 0;
        virtual u32 type() const   = 0;

        virtual core::task<mm::shptr<file>> create(core::cltoken token = {}) = 0;
    };

    bool register_socketer(socketer& value);

    void unregister_socketer(socketer& value);

    socketer* find_socketer(u16 family, u32 type);
} // namespace astia::fs
