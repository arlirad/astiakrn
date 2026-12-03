#include <astia/api/aio.h>
#include <astia/core/completion.hpp>

#include "aio_registry_test_support.hpp"
#include "support/aio_test_file.hpp"
#include "support/test.hpp"

using namespace astia;
#include <io/aio/dispatch.hpp>
#include <io/aio/handler.hpp>
#include <io/aio/registry.hpp>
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

namespace {
    constexpr u32 pin_failure_segments = mm::iovec::max_segments + 1;

    bool submit_pin_failure(aio::ring::ring_slot& slot, astia_rings* ring,
                            u64 user_data) {
        static char bytes[pin_failure_segments]{};

        static span<u8> ranges[pin_failure_segments];

        for (u32 i = 0; i < pin_failure_segments; ++i) {
            ranges[i] = span<u8>::bytes(reinterpret_cast<u64>(&bytes[i]), 1);
        }

        astia_sqe sqe{};

        sqe.user_data = user_data;

        return aio::dispatch::submit_socket_request(
            slot, ring, sqe, {}, ranges, pin_failure_segments,
            astia::io::direction::input, false, false, {});
    }

    u32 free_park_slots(const aio::ring::ring_slot& slot) {
        u32 free = 0;

        for (u32 i = 0; i < aio::ring::parked_operation_slots; ++i) {
            if (!slot.park[i].used)
                ++free;
        }

        return free;
    }
} // namespace

ASTIA_TEST(aio_pin_failure_with_full_cq_keeps_a_completion_only_outcome) {
    using namespace aio::test_support;

    reset_environment();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    const u32 baseline = free_park_slots(slot);

    fill_completion_queue(capture);

    ASTIA_CHECK(submit_pin_failure(slot, &capture.ring, 0x1301));
    ASTIA_CHECK(slot.park[0].used);
    ASTIA_CHECK(slot.park[0].type == aio::ring::parked_op::kind::oom_completion);
    ASTIA_CHECK(slot.park[0].operation == nullptr);
    ASTIA_CHECK(!slot.park[0].done);
    ASTIA_CHECK(slot.park[0].pending_cqe);
    ASTIA_CHECK(slot.park[0].pending_user_data == 0x1301);
    ASTIA_CHECK(slot.park[0].pending_result == -ENOMEM);
    ASTIA_CHECK(free_park_slots(slot) == baseline - 1);
    ASTIA_CHECK(capture.count() == capture.cq.entries);

    capture.consume(capture.cq.entries);
    aio::dispatch::retry_pending(slot, &capture.ring);

    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x1301);
    ASTIA_CHECK(capture.result(0) == -ENOMEM);
    ASTIA_CHECK(!slot.park[0].pending_cqe);
    ASTIA_CHECK(slot.park[0].done);

    capture.consume(1);
    aio::dispatch::retry_pending(slot, &capture.ring);
    ASTIA_CHECK(capture.count() == 0);

    release_parked(slot);
    slot.park[0].entries.release();
    ASTIA_CHECK(free_park_slots(slot) == baseline);

    install_current_process();

    auto* node = new aio_test::fake_file;

    node->submit_result = 1;

    const i32 fd = install_descriptor(aio_test::make_open_file(node));

    char byte = 'x';

    astia_sqe sqe{};

    sqe.fd        = fd;
    sqe.address   = reinterpret_cast<u64>(&byte);
    sqe.length    = 1;
    sqe.user_data = 0x1302;

    ASTIA_CHECK(aio::dispatch::submit_io(slot, &capture.ring, sqe,
                                         astia::io::direction::input, false));
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x1302);
    ASTIA_CHECK(capture.result(0) == 1);

    release_parked(slot);
    clear_descriptor(fd);
    ASTIA_CHECK(free_park_slots(slot) == baseline);
}

ASTIA_TEST(aio_pin_failure_with_free_cq_delivers_the_error_once) {
    using namespace aio::test_support;

    reset_environment();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    const u32 baseline = free_park_slots(slot);

    ASTIA_CHECK(submit_pin_failure(slot, &capture.ring, 0x1401));
    ASTIA_CHECK(slot.park[0].used);
    ASTIA_CHECK(slot.park[0].type == aio::ring::parked_op::kind::oom_completion);
    ASTIA_CHECK(slot.park[0].operation == nullptr);
    ASTIA_CHECK(slot.park[0].done);
    ASTIA_CHECK(!slot.park[0].pending_cqe);
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x1401);
    ASTIA_CHECK(capture.result(0) == -ENOMEM);

    aio::dispatch::retry_pending(slot, &capture.ring);
    ASTIA_CHECK(capture.count() == 1);

    release_parked(slot);
    ASTIA_CHECK(free_park_slots(slot) == baseline);
}

ASTIA_TEST(aio_pin_failure_saturation_reclaims_every_parked_slot) {
    using namespace aio::test_support;

    reset_environment();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    const u32 baseline = free_park_slots(slot);

    fill_completion_queue(capture);

    u32 submitted = 0;

    while (free_park_slots(slot) != 0) {
        ASTIA_CHECK(submit_pin_failure(slot, &capture.ring, 0x2000 + submitted));

        ++submitted;
    }

    ASTIA_CHECK(submitted == baseline);
    ASTIA_CHECK(capture.count() == capture.cq.entries);
    ASTIA_CHECK(!submit_pin_failure(slot, &capture.ring, 0x2fff));

    for (u32 i = 0; i < aio::ring::parked_operation_slots; ++i) {
        ASTIA_CHECK(slot.park[i].used);
        ASTIA_CHECK(slot.park[i].type == aio::ring::parked_op::kind::oom_completion);
        ASTIA_CHECK(slot.park[i].operation == nullptr);
        ASTIA_CHECK(slot.park[i].pending_cqe);
        ASTIA_CHECK(!slot.park[i].done);
    }

    capture.consume(capture.cq.entries);
    aio::dispatch::retry_pending(slot, &capture.ring);

    ASTIA_CHECK(capture.count() == baseline);

    for (u32 i = 0; i < baseline; ++i) {
        ASTIA_CHECK(capture.user_data(i) == 0x2000 + i);
        ASTIA_CHECK(capture.result(i) == -ENOMEM);
    }

    for (u32 i = 0; i < aio::ring::parked_operation_slots; ++i) {
        ASTIA_CHECK(!slot.park[i].pending_cqe);
        ASTIA_CHECK(slot.park[i].done);
    }

    capture.consume(baseline);
    release_parked(slot);
    ASTIA_CHECK(free_park_slots(slot) == baseline);
}

namespace {
    i32 install_read_file(long submit_result) {
        auto* node = new aio_test::fake_file;

        node->submit_result = submit_result;

        return aio::test_support::install_descriptor(aio_test::make_open_file(node));
    }

    bool submit_read(aio::ring::ring_slot& slot, astia_rings* ring, i32 fd, char* buffer,
                     u64 user_data) {
        astia_sqe sqe{};

        sqe.op        = OP_READ;
        sqe.fd        = fd;
        sqe.address   = reinterpret_cast<u64>(buffer);
        sqe.length    = 1;
        sqe.user_data = user_data;

        return aio::dispatch::submit_io(slot, ring, sqe, astia::io::direction::input,
                                        false);
    }

    astia_sqe cancel_for(u64 target, u64 user_data) {
        astia_sqe sqe{};

        sqe.op        = OP_CANCEL;
        sqe.offset    = target;
        sqe.user_data = user_data;

        return sqe;
    }

    void expect_cancel_pair(aio::test_support::cq_capture& capture, u64 target, u64 ack) {
        ASTIA_CHECK(capture.count() == 2);

        if (capture.count() != 2)
            return;

        ASTIA_CHECK(capture.user_data(0) == target);
        ASTIA_CHECK(capture.result(0) == -ECANCELED);
        ASTIA_CHECK(capture.user_data(1) == ack);
        ASTIA_CHECK(capture.result(1) == 0);
    }
} // namespace

ASTIA_TEST(aio_cancel_publishes_a_pending_completion_exactly_once) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    char                 buffer = 0;
    const i32            fd     = install_read_file(1);

    fill_completion_queue(capture);

    ASTIA_CHECK(submit_read(slot, &capture.ring, fd, &buffer, 0x6001));
    ASTIA_CHECK(slot.park[0].used);
    ASTIA_CHECK(!slot.park[0].done);
    ASTIA_CHECK(slot.park[0].pending_cqe);
    ASTIA_CHECK(slot.park[0].pending_user_data == 0x6001);
    ASTIA_CHECK(capture.count() == capture.cq.entries);

    capture.consume(capture.cq.entries);

    const astia_sqe cancel = cancel_for(0x6001, 0x6002);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
    expect_cancel_pair(capture, 0x6001, 0x6002);
    ASTIA_CHECK(slot.park[0].done);
    ASTIA_CHECK(!slot.park[0].pending_cqe);

    capture.consume(2);

    aio::dispatch::retry_pending(slot, &capture.ring);
    ASTIA_CHECK(capture.count() == 0);
    ASTIA_CHECK(aio::dispatch::publish_pending(&capture.ring, slot.park[0]));
    ASTIA_CHECK(capture.count() == 0);

    release_parked(slot);
}

ASTIA_TEST(aio_late_completion_after_cancel_is_a_noop) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    char                 buffer = 0;
    const i32            fd     = install_read_file(0);

    ASTIA_CHECK(submit_read(slot, &capture.ring, fd, &buffer, 0x6101));
    ASTIA_CHECK(slot.park[0].used);
    ASTIA_CHECK(!slot.park[0].done);
    ASTIA_CHECK(capture.count() == 0);

    const astia_sqe cancel = cancel_for(0x6101, 0x6102);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
    expect_cancel_pair(capture, 0x6101, 0x6102);
    ASTIA_CHECK(slot.park[0].done);

    capture.consume(2);

    aio::dispatch::complete_control(nullptr, &capture.ring, slot.park[0], 0);
    aio::dispatch::resume_parked(nullptr, &capture.ring, slot.park[0], &slot);
    ASTIA_CHECK(aio::dispatch::publish_pending(&capture.ring, slot.park[0]));

    aio::dispatch::retry_pending(slot, &capture.ring);
    ASTIA_CHECK(capture.count() == 0);

    release_parked(slot);
}

ASTIA_TEST(aio_cancel_of_a_completed_operation_posts_only_the_ack) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    char                 buffer = 0;
    const i32            fd     = install_read_file(1);

    ASTIA_CHECK(submit_read(slot, &capture.ring, fd, &buffer, 0x6201));
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x6201);
    ASTIA_CHECK(capture.result(0) == 1);
    ASTIA_CHECK(slot.park[0].done);

    capture.consume(1);

    const astia_sqe cancel = cancel_for(0x6201, 0x6202);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x6202);
    ASTIA_CHECK(capture.result(0) == -ENOENT);

    capture.consume(1);

    aio::dispatch::retry_pending(slot, &capture.ring);
    ASTIA_CHECK(capture.count() == 0);

    release_parked(slot);
}

ASTIA_TEST(aio_cancel_with_a_full_cq_leaves_the_sqe_and_operation_untouched) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    char                 buffer = 0;
    const i32            fd     = install_read_file(0);

    ASTIA_CHECK(submit_read(slot, &capture.ring, fd, &buffer, 0x6301));
    ASTIA_CHECK(slot.park[0].used);
    ASTIA_CHECK(!slot.park[0].done);
    ASTIA_CHECK(capture.count() == 0);

    fill_completion_queue(capture);

    const astia_sqe cancel = cancel_for(0x6301, 0x6302);

    ASTIA_CHECK(!aio::registry::dispatch(slot, &capture.ring, cancel));
    ASTIA_CHECK(!slot.park[0].done);
    ASTIA_CHECK(!slot.park[0].pending_cqe);
    ASTIA_CHECK(slot.park[0].operation != nullptr);
    ASTIA_CHECK(!slot.park[0].operation->request().cancellation_requested());
    ASTIA_CHECK(capture.count() == capture.cq.entries);

    capture.consume(capture.cq.entries);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
    expect_cancel_pair(capture, 0x6301, 0x6302);

    capture.consume(2);

    aio::dispatch::retry_pending(slot, &capture.ring);
    ASTIA_CHECK(capture.count() == 0);

    release_parked(slot);
}

ASTIA_TEST(aio_done_slot_never_publishes_a_stale_pending_record) {
    using namespace aio::test_support;

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    slot.park[0].used              = true;
    slot.park[0].done              = true;
    slot.park[0].pending_cqe       = true;
    slot.park[0].pending_user_data = 0x6401;
    slot.park[0].pending_result    = 5;

    ASTIA_CHECK(aio::dispatch::publish_pending(&capture.ring, slot.park[0]));
    ASTIA_CHECK(!slot.park[0].pending_cqe);
    ASTIA_CHECK(capture.count() == 0);

    slot.park[0].pending_cqe       = true;
    slot.park[0].pending_user_data = 0x6402;

    aio::dispatch::retry_pending(slot, &capture.ring);
    ASTIA_CHECK(capture.count() == 0);
    ASTIA_CHECK(aio::dispatch::publish_pending(&capture.ring, slot.park[0]));
    ASTIA_CHECK(!slot.park[0].pending_cqe);
    ASTIA_CHECK(capture.count() == 0);

    slot.park[0].clear();
}

ASTIA_TEST(aio_cancel_and_completion_post_exactly_two_cqes_under_stress) {
    using namespace aio::test_support;

    for (u32 round = 0; round < 256; ++round) {
        reset_environment();
        install_current_process();

        cq_capture           capture;
        aio::ring::ring_slot slot{};

        char                 buffer = 0;
        const i32            fd     = install_read_file(1);
        const u64            target = 0x10000 + round;

        fill_completion_queue(capture);

        ASTIA_CHECK(submit_read(slot, &capture.ring, fd, &buffer, target));
        ASTIA_CHECK(slot.park[0].pending_cqe);

        capture.consume(capture.cq.entries);

        const astia_sqe cancel = cancel_for(target, 0x20000 + round);

        ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
        expect_cancel_pair(capture, target, 0x20000 + round);
        ASTIA_CHECK(!slot.park[0].pending_cqe);

        aio::dispatch::retry_pending(slot, &capture.ring);
        ASTIA_CHECK(capture.count() == 2);

        release_parked(slot);
    }

    for (u32 round = 0; round < 256; ++round) {
        reset_environment();
        install_current_process();

        cq_capture           capture;
        aio::ring::ring_slot slot{};

        char                 buffer = 0;
        const i32            fd     = install_read_file(0);
        const u64            target = 0x30000 + round;

        ASTIA_CHECK(submit_read(slot, &capture.ring, fd, &buffer, target));
        ASTIA_CHECK(slot.park[0].used);

        const astia_sqe cancel = cancel_for(target, 0x40000 + round);

        ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
        expect_cancel_pair(capture, target, 0x40000 + round);

        aio::dispatch::complete_control(nullptr, &capture.ring, slot.park[0], 0);
        aio::dispatch::resume_parked(nullptr, &capture.ring, slot.park[0], &slot);
        ASTIA_CHECK(aio::dispatch::publish_pending(&capture.ring, slot.park[0]));
        aio::dispatch::retry_pending(slot, &capture.ring);
        ASTIA_CHECK(capture.count() == 2);

        release_parked(slot);
    }
}

ASTIA_TEST(aio_cancel_delivers_a_pending_pin_failure_once) {
    using namespace aio::test_support;

    reset_environment();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    const u32 baseline = free_park_slots(slot);

    fill_completion_queue(capture);
    ASTIA_CHECK(submit_pin_failure(slot, &capture.ring, 0x1501));

    capture.consume(capture.cq.entries);

    astia_sqe cancel{};

    cancel.op        = OP_CANCEL;
    cancel.offset    = 0x1501;
    cancel.user_data = 0x1502;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
    ASTIA_CHECK(capture.count() == 2);
    ASTIA_CHECK(capture.user_data(0) == 0x1501);
    ASTIA_CHECK(capture.result(0) == -ENOMEM);
    ASTIA_CHECK(capture.user_data(1) == 0x1502);
    ASTIA_CHECK(capture.result(1) == 0);
    ASTIA_CHECK(!slot.park[0].pending_cqe);
    ASTIA_CHECK(slot.park[0].done);

    capture.consume(2);
    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.result(0) == -ENOENT);

    release_parked(slot);
    ASTIA_CHECK(free_park_slots(slot) == baseline);
}
