#include <astia/api/aio.h>
#include <astia/core/completion.hpp>

#include "aio_registry_test_support.hpp"
#include "support/aio_test_file.hpp"
#include "support/test.hpp"

#include <atomic>
#include <thread>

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

ASTIA_TEST(aio_concurrent_cq_publishers_preserve_every_tail_update) {
    aio::ring::ring_slot slot{};

    slot.layout = aio::ring::ring_layout::make(4, 512);

    astia_rings* rings = reinterpret_cast<astia_rings*>(slot.map);

    rings->magic                      = RINGS_MAGIC;
    rings->version                    = API_VERSION;
    rings->features                   = FEAT_SINGLE_MMAP;
    rings->sq_entries                 = slot.layout.sq_entries;
    rings->cq_entries                 = slot.layout.cq_entries;
    rings->sq_off                     = slot.layout.sq_off;
    rings->cq_off                     = slot.layout.cq_off;
    rings->sqes_off                   = slot.layout.sqes_off;
    rings->cqes_off                   = slot.layout.cqes_off;
    slot.layout.cq(slot.map)->entries = slot.layout.cq_entries;
    slot.layout.cq(slot.map)->mask    = slot.layout.cq_mask;

    constexpr u32 producer_count     = 4;
    constexpr u32 posts_per_producer = 64;
    constexpr u32 expected           = producer_count * posts_per_producer;

    std::atomic<bool> started{false};
    std::atomic<bool> finished{false};
    std::atomic<u32>  consumed{0};

    std::thread consumer([&] {
        while (!started.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        while (!finished.load(std::memory_order_acquire) ||
               consumed.load(std::memory_order_relaxed) != expected) {
            astia_cq_ring* cq = slot.layout.cq(slot.map);

            const u32 head =
                astia::atomic_ref(cq->head).load(astia::memory_order::relaxed);
            const u32 tail =
                astia::atomic_ref(cq->tail).load(astia::memory_order::acquire);

            if (head == tail) {
                std::this_thread::yield();
                continue;
            }

            astia::atomic_ref(cq->head).store(head + 1, astia::memory_order::release);
            consumed.fetch_add(1, std::memory_order_relaxed);
        }
    });

    std::thread producers[producer_count];

    for (u32 producer = 0; producer < producer_count; ++producer) {
        producers[producer] = std::thread([&, producer] {
            started.store(true, std::memory_order_release);

            for (u32 i = 0; i < posts_per_producer; ++i) {
                while (!aio::ring::cq_post(slot, (producer << 16) | i,
                                           static_cast<i32>(i))) {
                    std::this_thread::yield();
                }
            }
        });
    }

    for (auto& producer : producers) {
        producer.join();
    }

    finished.store(true, std::memory_order_release);
    consumer.join();

    ASTIA_CHECK(consumed.load(std::memory_order_relaxed) == expected);
    ASTIA_CHECK(astia::atomic_ref(slot.layout.cq(slot.map)->tail)
                    .load(astia::memory_order::acquire) == expected);
}

ASTIA_TEST(aio_pending_park_cqe_releases_claim_when_cq_is_full) {
    aio::ring::ring_slot slot{};

    slot.layout = aio::ring::ring_layout::make(4, 64);

    astia_rings* rings = reinterpret_cast<astia_rings*>(slot.map);

    rings->magic                      = RINGS_MAGIC;
    rings->version                    = API_VERSION;
    rings->features                   = FEAT_SINGLE_MMAP;
    rings->sq_entries                 = slot.layout.sq_entries;
    rings->cq_entries                 = slot.layout.cq_entries;
    rings->sq_off                     = slot.layout.sq_off;
    rings->cq_off                     = slot.layout.cq_off;
    rings->sqes_off                   = slot.layout.sqes_off;
    rings->cqes_off                   = slot.layout.cqes_off;
    slot.layout.sq(slot.map)->entries = slot.layout.sq_entries;
    slot.layout.sq(slot.map)->mask    = slot.layout.sq_mask;
    slot.layout.cq(slot.map)->entries = slot.layout.cq_entries;
    slot.layout.cq(slot.map)->mask    = slot.layout.cq_mask;

    astia_cq_ring* cq = slot.layout.cq(slot.map);

    cq->head = 0;
    cq->tail = cq->entries;

    auto& op = slot.park[0];

    op.used              = true;
    op.slot              = &slot;
    op.generation        = 1;
    op.pending_cqe       = true;
    op.pending_user_data = 0x9911;
    op.pending_result    = 17;

    ASTIA_CHECK(!aio::dispatch::publish_pending(rings, op));
    ASTIA_CHECK(op.owner == aio::ring::parked_op::claim::none);
    ASTIA_CHECK(op.pending_cqe);

    cq->head = cq->tail;

    ASTIA_CHECK(aio::dispatch::publish_pending(rings, op));
    ASTIA_CHECK(!op.pending_cqe);
    ASTIA_CHECK(op.done);
    ASTIA_CHECK(cq->tail == cq->head + 1);
    ASTIA_CHECK(slot.layout.cqe(slot.map, cq->head)->user_data == 0x9911);
}

ASTIA_TEST(aio_concurrent_pending_retries_publish_one_detached_cqe) {
    aio::ring::ring_slot slot{};

    slot.layout = aio::ring::ring_layout::make(4, 64);

    astia_rings* rings = reinterpret_cast<astia_rings*>(slot.map);

    rings->magic                      = RINGS_MAGIC;
    rings->version                    = API_VERSION;
    rings->features                   = FEAT_SINGLE_MMAP;
    rings->sq_entries                 = slot.layout.sq_entries;
    rings->cq_entries                 = slot.layout.cq_entries;
    rings->sq_off                     = slot.layout.sq_off;
    rings->cq_off                     = slot.layout.cq_off;
    rings->sqes_off                   = slot.layout.sqes_off;
    rings->cqes_off                   = slot.layout.cqes_off;
    slot.layout.cq(slot.map)->entries = slot.layout.cq_entries;
    slot.layout.cq(slot.map)->mask    = slot.layout.cq_mask;
    slot.pending_detached[0]          = {0x4422, 23, true, true, false, 9};

    std::atomic<bool> go{false};

    std::thread first([&] {
        while (!go.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        aio::dispatch::retry_pending(slot, rings);
    });
    std::thread second([&] {
        while (!go.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        aio::dispatch::retry_pending(slot, rings);
    });

    go.store(true, std::memory_order_release);
    first.join();
    second.join();

    ASTIA_CHECK(!slot.pending_detached[0].used);
    ASTIA_CHECK(slot.layout.cq(slot.map)->tail == 1);
    ASTIA_CHECK(slot.layout.cqe(slot.map, 0)->user_data == 0x4422);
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
    struct read_file {
        mm::shptr<fs::open_file> handle;
        i32                      fd = -1;
    };

    read_file install_read_file(long submit_result) {
        auto* node = new aio_test::fake_file;

        node->submit_result = submit_result;

        read_file result{};

        result.handle = aio_test::make_open_file(node);
        result.fd     = aio::test_support::install_descriptor(result.handle);

        return result;
    }

    bool submit_read(aio::ring::ring_slot& slot, astia_rings* ring, i32 fd, char* buffer,
                     u64 user_data) {
        astia_sqe sqe{};

        sqe.op        = OP_READ;
        sqe.fd        = fd;
        sqe.address   = reinterpret_cast<u64>(buffer);
        sqe.length    = 1;
        sqe.user_data = user_data;

        return aio::registry::dispatch(slot, ring, sqe);
    }

    astia_sqe cancel_for(u64 target, u64 user_data) {
        astia_sqe sqe{};

        sqe.op        = OP_CANCEL;
        sqe.offset    = target;
        sqe.user_data = user_data;

        return sqe;
    }
} // namespace

ASTIA_TEST(aio_cancel_of_a_completed_operation_posts_only_the_ack) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    char buffer = 0;

    const read_file file = install_read_file(1);

    ASTIA_CHECK(submit_read(slot, &capture.ring, file.fd, &buffer, 0x6201));
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x6201);
    ASTIA_CHECK(capture.result(0) == 1);

    capture.consume(1);

    const astia_sqe cancel = cancel_for(0x6201, 0x6202);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x6202);
    ASTIA_CHECK(capture.result(0) == -ENOENT);

    capture.consume(1);

    aio::dispatch::retry_pending(slot, &capture.ring);
    ASTIA_CHECK(capture.count() == 0);

    clear_descriptor(file.fd);
}

ASTIA_TEST(aio_cancel_publishes_a_pending_completion_exactly_once) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    char buffer = 0;

    const read_file file = install_read_file(0);

    ASTIA_CHECK(submit_read(slot, &capture.ring, file.fd, &buffer, 0x6001));
    ASTIA_CHECK(slot.detached_head != nullptr);
    ASTIA_CHECK(capture.count() == 0);

    const astia_sqe cancel = cancel_for(0x6001, 0x6002);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x6002);
    ASTIA_CHECK(capture.result(0) == 0);

    // Re-drive the parked request: it observes the cancellation and the
    // runner publishes the target's -ECANCELED exactly once.
    file.handle->parent()->pending().service();

    ASTIA_CHECK(capture.count() == 2);
    ASTIA_CHECK(capture.user_data(1) == 0x6001);
    ASTIA_CHECK(capture.result(1) == -ECANCELED);

    capture.consume(2);

    // A second re-drive (a late device nudge) must not post anything more.
    file.handle->parent()->pending().service();
    aio::dispatch::retry_pending(slot, &capture.ring);

    ASTIA_CHECK(capture.count() == 0);

    clear_descriptor(file.fd);
}

ASTIA_TEST(aio_cancel_with_a_full_cq_leaves_the_sqe_and_operation_untouched) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    char buffer = 0;

    const read_file file = install_read_file(0);

    ASTIA_CHECK(submit_read(slot, &capture.ring, file.fd, &buffer, 0x6301));
    ASTIA_CHECK(slot.detached_head != nullptr);
    ASTIA_CHECK(capture.count() == 0);

    fill_completion_queue(capture);

    const astia_sqe cancel = cancel_for(0x6301, 0x6302);

    ASTIA_CHECK(!aio::registry::dispatch(slot, &capture.ring, cancel));
    ASTIA_CHECK(slot.detached_head != nullptr);
    ASTIA_CHECK(slot.detached_head->cancel.get() != nullptr);
    ASTIA_CHECK(!slot.detached_head->cancel->token().canceled());
    ASTIA_CHECK(capture.count() == capture.cq.entries);

    capture.consume(capture.cq.entries);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));
    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.user_data(0) == 0x6302);

    file.handle->parent()->pending().service();

    ASTIA_CHECK(capture.count() == 2);
    ASTIA_CHECK(capture.user_data(1) == 0x6301);
    ASTIA_CHECK(capture.result(1) == -ECANCELED);

    capture.consume(2);

    clear_descriptor(file.fd);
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

        char buffer = 0;

        const read_file file = install_read_file(0);

        const u64 target = 0x10000 + round;

        ASTIA_CHECK(submit_read(slot, &capture.ring, file.fd, &buffer, target));
        ASTIA_CHECK(slot.detached_head != nullptr);

        const astia_sqe cancel = cancel_for(target, 0x20000 + round);

        ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel));

        file.handle->parent()->pending().service();

        ASTIA_CHECK(capture.count() == 2);
        ASTIA_CHECK(capture.user_data(0) == 0x20000 + round);
        ASTIA_CHECK(capture.result(0) == 0);
        ASTIA_CHECK(capture.user_data(1) == target);
        ASTIA_CHECK(capture.result(1) == -ECANCELED);

        capture.consume(2);

        aio::dispatch::retry_pending(slot, &capture.ring);
        ASTIA_CHECK(capture.count() == 0);

        clear_descriptor(file.fd);
    }
}
