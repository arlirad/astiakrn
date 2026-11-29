#pragma once

namespace astia::fs {
    class file;

    /// Wake AIO readiness waiters parked on `value` (poll/select).  A socket
    /// backend calls this from the context that makes progress, after its
    /// poll() would now report a new event.  Safe with `nullptr`.
    void notify_ready(file* value);
} // namespace astia::fs
