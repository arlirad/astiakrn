#pragma once

#include <astia/api/aio.h>
#include <astia/core/spinlock.hpp>
#include <astia/io.hpp>

namespace astia::io {
    /// A target-owned queue of parked requests.  submit() that cannot finish
    /// appends here; the target's readiness path re-drives the queue in task
    /// context and completes each request's existing completion.
    class request_queue {
        public:
        constexpr explicit request_queue(io_target& owner) : _owner(owner) {}

        request_queue(const request_queue&)            = delete;
        request_queue& operator=(const request_queue&) = delete;

        static constexpr u32 max_pending = ASTIA_AIO_MAX_PARKED_OPERATIONS;

        bool park(request& request);
        void cancel(request& request);
        void service();
        bool empty();
        bool full();

        /// True when an already-parked request in the same direction must
        /// run before `request`.
        bool has_older(const request& request);

        private:
        struct drive_outcome {
            bool    finished = false;
            bool    busy     = false;
            bool    failed   = false;
            long    result   = 0;
            error_t error    = error_t::enone;
        };

        bool drive(request& request, drive_outcome& outcome);
        void insert_locked(request& request);

        io_target&     _owner;
        request*       _head  = nullptr;
        request*       _tail  = nullptr;
        u32            _count = 0;
        core::spinlock _lock;
    };
} // namespace astia::io
