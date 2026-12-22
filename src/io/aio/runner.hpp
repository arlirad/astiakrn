#pragma once

#include <astia/atomic.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/completion.hpp>
#include <astia/mm/share.hpp>
#include <astia/mm/shptr.hpp>

#include "handler.hpp"

namespace astia::io::aio::runner {
    /// One in-flight detached operation: its cancellation child, the inline
    /// "consumed" handshake, and the slot link used to find it from io_cancel.
    struct detached_state {
        explicit detached_state(core::clsource& root)
            : cancel(mm::share<core::clsource>(root)) {
            if (cancel) {
                wake_slot.signal = &wake;

                cancel->attach_wake(wake_slot);
            }
        }

        ~detached_state() {
            if (cancel)
                cancel->detach_wake(wake_slot);
        }

        /// Shared with parked operations that outlive this state: the state
        /// itself is released as soon as the operation parks, but a parked
        /// operation still has to observe cancellation of this token.
        mm::shptr<core::clsource> cancel;
        core::completion<u8>      wake;
        core::wake_registration   wake_slot;
        astia::atomic<bool>       consumed{true};
        astia::atomic<bool>       result_sealed{false};
        u64                       user_data = 0;
        /// Completion record this operation reserved, and whether a reclaim
        /// already completed it.  Both are guarded by the ring lock.
        u32             pending_index = ~u32{0};
        bool            abandoned     = false;
        detached_state* next          = nullptr;
    };

    /// Create an operation state whose cancellation source is a child of the
    /// ring owner's process root.  Returns an empty pointer on allocation
    /// failure.
    mm::shptr<detached_state> make_state(ring::ring_slot& slot, u64 user_data);

    core::cltoken token(const detached_state* state);

    /// Keep the cancellation source that backs `token` alive for a parked
    /// operation.  Returns an empty pointer when the token does not belong to
    /// a runner state (for example a caller-owned source in a host test).
    mm::shptr<core::clsource> retain_source(ring::ring_slot&     slot,
                                            const core::cltoken& token);

    /// The state's result latch, or null when the token belongs to no live
    /// operation.  Setting it keeps a terminal result from being rewritten to
    /// -ECANCELED when cancellation races completion.
    astia::atomic<bool>* result_seal(ring::ring_slot& slot, const core::cltoken& token);

    /// Adopt an operation: run it inline, register it in the slot while it is
    /// in flight, and publish its CQE when the continuation finishes.  The
    /// caller must hold the ring lock.
    bool launch(core::task<aio_result> operation, mm::shptr<detached_state> state,
                ring::ring_slot& slot, astia_rings* ring, const astia_sqe& sqe);

    /// Complete pending detached operations whose driver has not resumed
    /// within the reclaim bound (or all of them when `force`, e.g. at process
    /// exit) with -ECANCELED, releasing their completion records so a lost
    /// wake can never wedge the ring.  The caller holds the ring lock.
    bool reclaim_pending(ring::ring_slot& slot, astia_rings* ring, bool force = false);
} // namespace astia::io::aio::runner
