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
} // namespace

ASTIA_TEST(aio_pending_completion_is_reclaimed_on_exit) {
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
    ASTIA_CHECK(slot.pending_detached[0].used);
    ASTIA_CHECK(!slot.pending_detached[0].ready);

    // Only the exit path reclaims - a live operation may legitimately wait
    // forever for its device (#1210).
    ASTIA_CHECK(aio::runner::reclaim_pending(slot, &capture.ring));
    ASTIA_CHECK(slot.detached_ops.load(astia::memory_order::acquire) == 0);
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.result(0) == -ECANCELED);
    ASTIA_CHECK(capture.user_data(0) == 0x7002);

    // A late resume of the abandoned operation must own nothing: no second
    // completion and no second detached decrement.
    (void) pending.complete(aio::aio_result(7));

    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(slot.detached_ops.load(astia::memory_order::acquire) == 0);
}
