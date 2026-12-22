#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/core/completion.hpp>

#include "aio_registry_test_support.hpp"
#include "support/test.hpp"

using namespace astia;
#include <io/aio/handler.hpp>
#include <io/aio/ring.hpp>
#include <io/aio/runner.hpp>

namespace {
    namespace aio = astia::io::aio;

    core::task<aio::aio_result> waiting(core::completion<aio::aio_result>& pending) {
        const auto value = co_await pending;

        co_return value ? value.value : aio::aio_result(astia::error_t::eio);
    }

    mm::shptr<aio::runner::detached_state> make_state(core::clsource& root) {
        return mm::shptr<aio::runner::detached_state>(
            new aio::runner::detached_state(root));
    }

    /// The host clock runs at 1 kHz; the reclaim bound is detached_reclaim_ns.
    void advance_past_reclaim_bound() {
        aio::test_support::add_timer_ticks(aio::ring::detached_reclaim_ns / 1'000'000u +
                                           1'000u);
    }
} // namespace

ASTIA_TEST(aio_pending_completion_is_reclaimed_after_the_bound) {
    using namespace aio::test_support;

    reset_environment();

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe{};

    sqe.user_data = 0x7001;

    core::clsource                    root;
    core::completion<aio::aio_result> pending;
    const auto                        state = make_state(root);

    ASTIA_CHECK(aio::runner::launch(waiting(pending), state, slot, &capture.ring, sqe));
    ASTIA_CHECK(slot.detached_ops.load(astia::memory_order::acquire) == 1);
    ASTIA_CHECK(slot.pending_detached[0].used);
    ASTIA_CHECK(!slot.pending_detached[0].ready);

    // Inside the bound nothing is reclaimed.
    ASTIA_CHECK(!aio::runner::reclaim_pending(slot, &capture.ring));

    advance_past_reclaim_bound();

    ASTIA_CHECK(aio::runner::reclaim_pending(slot, &capture.ring));
    ASTIA_CHECK(slot.detached_ops.load(astia::memory_order::acquire) == 0);
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.result(0) == -ECANCELED);
    ASTIA_CHECK(capture.user_data(0) == 0x7001);

    // A late resume of the abandoned operation must own nothing: no second
    // completion and no second detached decrement.
    (void) pending.complete(aio::aio_result(7));

    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(slot.detached_ops.load(astia::memory_order::acquire) == 0);
}

ASTIA_TEST(aio_pending_completion_is_reclaimed_on_exit_ignoring_the_bound) {
    using namespace aio::test_support;

    reset_environment();

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe{};

    sqe.user_data = 0x7002;

    core::clsource                    root;
    core::completion<aio::aio_result> pending;
    const auto                        state = make_state(root);

    ASTIA_CHECK(aio::runner::launch(waiting(pending), state, slot, &capture.ring, sqe));
    ASTIA_CHECK(slot.detached_ops.load(astia::memory_order::acquire) == 1);

    // Exit reclaims even though the bound has not passed.
    ASTIA_CHECK(aio::runner::reclaim_pending(slot, &capture.ring, true));
    ASTIA_CHECK(slot.detached_ops.load(astia::memory_order::acquire) == 0);
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.result(0) == -ECANCELED);

    // Let the abandoned operation finish so its coroutine frame is released;
    // in production a driver that never resumes keeps that frame (the ring,
    // not the frame, is what the reclaim protects).
    (void) pending.complete(aio::aio_result(0));
}

ASTIA_TEST(aio_parked_completion_is_not_reclaimed_by_the_bound) {
    using namespace aio::test_support;

    reset_environment();

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe{};

    sqe.user_data = 0x7003;

    core::clsource                    root;
    core::completion<aio::aio_result> pending;
    const auto                        state = make_state(root);

    ASTIA_CHECK(aio::runner::launch(waiting(pending), state, slot, &capture.ring, sqe));

    // The operation is parked on its device: it is legitimately waiting, so
    // the bound must not reclaim it.
    slot.park[0].used  = true;
    slot.park[0].type  = aio::ring::parked_op::kind::operation;
    slot.park[0].token = state->cancel->token();

    advance_past_reclaim_bound();

    ASTIA_CHECK(!aio::runner::reclaim_pending(slot, &capture.ring));
    ASTIA_CHECK(slot.detached_ops.load(astia::memory_order::acquire) == 1);
    ASTIA_CHECK(capture.count() == 0);

    // Exit reclaims regardless.
    ASTIA_CHECK(aio::runner::reclaim_pending(slot, &capture.ring, true));
    ASTIA_CHECK(slot.detached_ops.load(astia::memory_order::acquire) == 0);

    slot.park[0].clear();

    // Release the abandoned operation's frame as above.
    (void) pending.complete(aio::aio_result(0));
}
