#include <astia/api/aio.h>
#include <astia/core/completion.hpp>

#include "aio_registry_test_support.hpp"
#include "support/test.hpp"

using namespace astia;
#include <io/aio/dispatch.hpp>
#include <io/aio/handler.hpp>
#include <io/aio/ring.hpp>
#include <io/aio/runner.hpp>

namespace {
    namespace aio = astia::io::aio;

    core::task<aio::aio_result> counted(u32& executions, i32 result) {
        ++executions;

        co_return result;
    }

    core::task<aio::aio_result> counted_wait(core::completion<aio::aio_result>& pending,
                                             u32& executions) {
        const auto value = co_await pending;

        ++executions;

        co_return value ? value.value : aio::aio_result(astia::error_t::eio);
    }

    mm::shptr<aio::runner::detached_state> make_state(core::clsource& root) {
        return mm::shptr<aio::runner::detached_state>(
            new aio::runner::detached_state(root));
    }

    void fill_completion_queue(aio::test_support::cq_capture& capture) {
        capture.cq.tail = capture.cq.entries;
    }

    void fill_detached_slots(aio::ring::ring_slot& slot) {
        for (u32 i = 0; i < aio::kernel_ring_max_entries; ++i) {
            slot.pending_detached[i] = {0xabc00000u + i, static_cast<i32>(i), true, true};
        }
    }

    void fill_detached_reservations(aio::ring::ring_slot& slot) {
        for (u32 i = 0; i < aio::kernel_ring_max_entries; ++i) {
            slot.pending_detached[i] = {0xabc00000u + i, 0, true, false};
        }
    }
} // namespace

ASTIA_TEST(aio_detached_completion_survives_a_full_cq_once) {
    using namespace aio::test_support;

    reset_environment();

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe{};

    fill_completion_queue(capture);

    sqe.user_data = 0x7001;

    core::clsource root;
    const auto     state = make_state(root);

    u32 executions = 0;

    ASTIA_CHECK(
        aio::runner::launch(counted(executions, 13), state, slot, &capture.ring, sqe));
    ASTIA_CHECK(executions == 1);
    ASTIA_CHECK(slot.pending_detached[0].used);
    ASTIA_CHECK(slot.pending_detached[0].ready);
    ASTIA_CHECK(slot.pending_detached[0].user_data == 0x7001);
    ASTIA_CHECK(slot.pending_detached[0].result == 13);

    capture.consume(capture.cq.entries);
    aio::dispatch::retry_pending(slot, &capture.ring);

    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x7001);
    ASTIA_CHECK(capture.result(0) == 13);
    ASTIA_CHECK(!slot.pending_detached[0].used);
    ASTIA_CHECK(executions == 1);

    aio::dispatch::retry_pending(slot, &capture.ring);
    ASTIA_CHECK(capture.count() == 1);
}

ASTIA_TEST(aio_exhausted_detached_records_complete_with_ebusy_without_running) {
    using namespace aio::test_support;

    reset_environment();

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe{};

    fill_detached_reservations(slot);

    sqe.user_data = 0xb001;

    core::clsource root;

    u32 executions = 0;

    ASTIA_CHECK(aio::runner::launch(counted(executions, 3), make_state(root), slot,
                                    &capture.ring, sqe));
    ASTIA_CHECK(executions == 0);
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == sqe.user_data);
    ASTIA_CHECK(capture.result(0) == -EBUSY);

    for (u32 i = 0; i < aio::kernel_ring_max_entries; ++i) {
        ASTIA_CHECK(slot.pending_detached[i].used);
        ASTIA_CHECK(!slot.pending_detached[i].ready);

        aio::ring::publish_detached_cqe(slot, i, static_cast<i32>(i));
    }

    capture.consume(1);
    aio::dispatch::retry_pending(slot, &capture.ring);

    ASTIA_CHECK(capture.count() == aio::kernel_ring_max_entries);

    for (u32 i = 0; i < aio::kernel_ring_max_entries; ++i) {
        ASTIA_CHECK(capture.user_data(i) == 0xabc00000u + i);
        ASTIA_CHECK(capture.result(i) == static_cast<i32>(i));
    }

    capture.consume(aio::kernel_ring_max_entries);

    ASTIA_CHECK(aio::runner::launch(counted(executions, 7), make_state(root), slot,
                                    &capture.ring, sqe));
    ASTIA_CHECK(executions == 1);
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == sqe.user_data);
    ASTIA_CHECK(capture.result(0) == 7);
}

ASTIA_TEST(aio_doubly_saturated_ring_refuses_before_execution_and_recovers) {
    using namespace aio::test_support;

    reset_environment();

    for (u32 round = 0; round < 4; ++round) {
        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe{};

        fill_completion_queue(capture);
        fill_detached_slots(slot);

        sqe.user_data = 0xa000 + round;

        core::clsource root;

        u32 executions = 0;

        ASTIA_CHECK(!aio::runner::launch(counted(executions, 3), make_state(root), slot,
                                         &capture.ring, sqe));
        ASTIA_CHECK(executions == 0);

        capture.consume(capture.cq.entries);
        aio::dispatch::retry_pending(slot, &capture.ring);

        ASTIA_CHECK(capture.count() == aio::kernel_ring_max_entries);

        for (u32 i = 0; i < aio::kernel_ring_max_entries; ++i) {
            ASTIA_CHECK(capture.user_data(i) == 0xabc00000u + i);
            ASTIA_CHECK(capture.result(i) == static_cast<i32>(i));
        }

        capture.consume(aio::kernel_ring_max_entries);
        aio::dispatch::retry_pending(slot, &capture.ring);
        ASTIA_CHECK(capture.count() == 0);

        ASTIA_CHECK(aio::runner::launch(counted(executions, 7), make_state(root), slot,
                                        &capture.ring, sqe));
        ASTIA_CHECK(executions == 1);
        ASTIA_CHECK(capture.count() == 1);
        ASTIA_CHECK(capture.user_data(0) == sqe.user_data);
        ASTIA_CHECK(capture.result(0) == 7);
        ASTIA_CHECK(!slot.pending_detached[0].used);
    }
}

ASTIA_TEST(aio_suspended_completion_is_delivered_once_when_cq_fills) {
    using namespace aio::test_support;

    reset_environment();

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe{};

    sqe.user_data = 0x9001;

    core::clsource                    root;
    const auto                        state = make_state(root);
    core::completion<aio::aio_result> pending;

    u32 executions = 0;

    ASTIA_CHECK(aio::runner::launch(counted_wait(pending, executions), state, slot,
                                    &capture.ring, sqe));
    ASTIA_CHECK(executions == 0);
    ASTIA_CHECK(slot.pending_detached[0].used);
    ASTIA_CHECK(!slot.pending_detached[0].ready);

    fill_completion_queue(capture);

    ASTIA_CHECK(pending.complete(aio::aio_result{21}));
    ASTIA_CHECK(executions == 1);
    ASTIA_CHECK(slot.pending_detached[0].used);
    ASTIA_CHECK(slot.pending_detached[0].ready);
    ASTIA_CHECK(capture.count() == capture.cq.entries);

    capture.consume(capture.cq.entries);
    aio::dispatch::retry_pending(slot, &capture.ring);

    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x9001);
    ASTIA_CHECK(capture.result(0) == 21);
    ASTIA_CHECK(!slot.pending_detached[0].used);

    aio::dispatch::retry_pending(slot, &capture.ring);
    ASTIA_CHECK(capture.count() == 1);
}
