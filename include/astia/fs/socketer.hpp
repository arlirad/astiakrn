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

        /// `protocol` is the third socket(2) argument: a raw socket selects the
        /// IP protocol it speaks, the typed factories ignore it.
        virtual core::task<mm::shptr<file>> create(u32           protocol,
                                                   core::cltoken token = {}) = 0;
    };

    bool register_socketer(socketer& value);

    /// Retires `value` and blocks until every in-flight lookup reference has
    /// been dropped.  A module's finalizer calls this before its image is
    /// unmapped, so a create() that is parked on the returned handle keeps the
    /// module mapped until it finishes.
    void unregister_socketer(socketer& value);

    /// Retained reference to the factory: the object (and, through
    /// `unregister_socketer`, its module image) stays live until the last copy
    /// is dropped.  Callers must keep the handle alive across every await.
    mm::shptr<socketer> find_socketer(u16 family, u32 type);
} // namespace astia::fs
