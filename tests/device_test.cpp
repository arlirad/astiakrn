#include <astia/api/errno.h>
#include <astia/core/resume_queue.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device.hpp>
#include <astia/dev/device_file.hpp>

#include "test.hpp"

#include <atomic>
#include <cstdlib>
#include <thread>

namespace astia::mm::heap {
    optional<u8*> alloc(usz size) {
        return static_cast<u8*>(std::malloc(size));
    }

    void free(void* value) {
        std::free(value);
    }
}

namespace astia::core::detail {
    task_link* test_pump_root = nullptr;

    task_link* task_pump_root() {
        return test_pump_root;
    }
} // namespace astia::core::detail

namespace {
    class submit_only_file final : public astia::fs::file {
        public:
        long submit(astia::io::request& request) override {
            ++calls;
            stable    = request.stable();
            direction = request.direction();
            return static_cast<long>(request.length());
        }

        int                  calls     = 0;
        bool                 stable    = false;
        astia::io::direction direction = astia::io::direction::input;
    };

    class dispatch_file final : public astia::fs::file,
                                public astia::fs::readable,
                                public astia::fs::writable {
        public:
        astia::optional<astia::fs::readable&> as_readable() override {
            return *this;
        }

        astia::optional<astia::fs::writable&> as_writable() override {
            return *this;
        }

        astia::core::task<astia::i64> readv(astia::span<const astia::fs::buffer> buffers,
                                            astia::u64 offset, astia::core::cltoken token,
                                            bool nonblock) override {
            return submit_readv(buffers, offset, token, nonblock);
        }

        astia::core::task<astia::i64> writev(astia::span<const astia::fs::buffer> buffers,
                                             astia::u64                           offset,
                                             astia::core::cltoken                 token,
                                             bool nonblock) override {
            return submit_writev(buffers, offset, token, nonblock);
        }

        long submit(astia::io::request& request) override {
            ++submits;
            return static_cast<long>(request.length());
        }

        int submits = 0;
    };

    class memory_file final : public astia::fs::file, public astia::fs::writable {
        public:
        astia::optional<astia::fs::writable&> as_writable() override {
            return *this;
        }

        astia::core::task<astia::i64> writev(astia::span<const astia::fs::buffer> buffers,
                                             astia::u64                           offset,
                                             astia::core::cltoken                 token,
                                             bool nonblock) override {
            return submit_writev(buffers, offset, token, nonblock);
        }

        long size() const override {
            return static_cast<long>(_size);
        }

        astia::u64 length() const {
            return _size;
        }

        astia::u8 byte(astia::u64 index) const {
            return _storage[index];
        }

        astia::u32 max_write = ~astia::u32{0};

        protected:
        long write_ready(const void* buffer, astia::u32 length,
                         astia::u64 offset) override {
            if (buffer == nullptr && length != 0)
                return -EFAULT;

            const astia::u32 count = length < max_write ? length : max_write;

            if (offset > sizeof _storage || count > sizeof _storage - offset)
                return -ENOSPC;

            const auto* source = static_cast<const astia::u8*>(buffer);

            for (astia::u32 i = 0; i < count; ++i) {
                _storage[offset + i] = source[i];
            }

            if (offset + count > _size)
                _size = offset + count;

            return static_cast<long>(count);
        }

        private:
        astia::u8  _storage[64]{};
        astia::u64 _size = 0;
    };

    class test_device final : public astia::dev::device {
        public:
        explicit test_device(const char* name) : device(name, astia::dev::dv_sync) {}

        using device::read;
        using device::write;

        long read(void*, astia::u32, astia::u64) override {
            return 0;
        }

        long write(const void*, astia::u32, astia::u64) override {
            return 0;
        }
    };

    class parked_device final : public astia::dev::device {
        public:
        parked_device() : device("parked", astia::dev::dv_mqueue) {}

        long read(void*, astia::u32, astia::u64) override {
            return -EIO;
        }

        long write(const void*, astia::u32, astia::u64) override {
            return -EIO;
        }

        // Models the park protocol: keep no address of the request, only the
        // fact that the engine was asked to resume it later.
        long submit(astia::io::request& request) override {
            ++parks;
            request.device().owner = this;
            request.stage(1);

            return 0;
        }

        astia::u32 parks = 0;
    };

    class queue_device final : public astia::dev::device {
        public:
        queue_device() : device("queue", astia::dev::dv_mqueue) {}

        long read(void*, astia::u32, astia::u64) override {
            return -EIO;
        }

        long write(const void*, astia::u32, astia::u64) override {
            return -EIO;
        }

        long submit(astia::io::request& request) override {
            if (!ready)
                return 0;
            if (request.buffer() != nullptr)
                __builtin_memset(request.buffer(), 0x5a, request.length());
            return static_cast<long>(request.length());
        }

        bool ready = false;
    };

    class parking_blkdev final : public astia::dev::blk::blkdev {
        public:
        parking_blkdev() : blkdev("parking-blk", 128, 2) {
            for (astia::u32 i = 0; i < 128; ++i) {
                storage_[i] = static_cast<astia::u8>('a' + static_cast<char>(i % 26));
            }
        }

        long submit(astia::io::request& request) override {
            if (park_reads && request.uncached() &&
                request.direction() == astia::io::direction::input) {
                ++parks;

                return 0;
            }

            return astia::dev::blk::blkdev::submit(request);
        }

        astia::u8  storage_[128]{};
        bool       park_reads = true;
        astia::u32 parks      = 0;

        private:
        long read_blocks(void* buffer, astia::u32 length, astia::u64 offset) override {
            if (offset > 128 || length > 128 - offset)
                return -EINVAL;

            __builtin_memcpy(buffer, storage_ + offset, length);

            return static_cast<long>(length);
        }

        long write_blocks(const void* buffer, astia::u32 length,
                          astia::u64 offset) override {
            if (offset > 128 || length > 128 - offset)
                return -EINVAL;

            __builtin_memcpy(storage_ + offset, buffer, length);

            return static_cast<long>(length);
        }
    };

    class ordering_target final : public astia::io::io_target {
        public:
        astia::io::request_queue& pending() override {
            return _queue;
        }

        void service_ready() override {
            _queue.service();
        }

        void cancel(astia::io::request& request) override {
            _queue.cancel(request);
        }

        long submit(astia::io::request& request) override {
            if (active == &request) {
                active = nullptr;

                return static_cast<long>(request.length());
            }

            if (active != nullptr)
                return -EBUSY;

            if (!accepted_once) {
                accepted_once = true;
                active        = &request;

                return 0;
            }

            return static_cast<long>(request.length());
        }

        astia::io::request* active        = nullptr;
        bool                accepted_once = false;

        private:
        astia::io::request_queue _queue{*this};
    };

    class requeue_ordering_target final : public astia::io::io_target {
        public:
        astia::io::request_queue& pending() override {
            return _queue;
        }

        void service_ready() override {
            _queue.service();
        }

        void cancel(astia::io::request& request) override {
            _queue.cancel(request);
        }

        long submit(astia::io::request& request) override {
            if (call_count < sizeof calls / sizeof calls[0])
                calls[call_count] = &request;

            ++call_count;

            if (to_park != nullptr) {
                astia::io::request* pending_request = to_park;

                to_park = nullptr;

                (void) _queue.park(*pending_request);

                return 0;
            }

            return static_cast<long>(request.length());
        }

        astia::io::request* to_park = nullptr;
        astia::io::request* calls[4]{};
        unsigned            call_count = 0;

        private:
        astia::io::request_queue _queue{*this};
    };

    class blocking_device final : public astia::dev::device {
        public:
        blocking_device() : device("blocking", astia::dev::dv_sync) {}

        std::atomic<bool> entered{false};
        std::atomic<bool> allow{false};

        long read(void*, astia::u32, astia::u64) override {
            return -EIO;
        }

        long write(const void*, astia::u32, astia::u64) override {
            return -EIO;
        }

        long submit(astia::io::request&) override {
            entered.store(true, std::memory_order_release);
            while (!allow.load(std::memory_order_acquire))
                std::this_thread::yield();
            return -EIO;
        }
    };

    void mark_quiesced(void* context, astia::u64) {
        static_cast<std::atomic<bool>*>(context)->store(true, std::memory_order_release);
    }
}

ASTIA_TEST(device_constructor_does_not_probe_past_name_capacity) {
    const char name[15] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h',
                           'i', 'j', 'k', 'l', 'm', 'n', 'o'};

    test_device device(name);

    ASTIA_CHECK(device.name()[14] == 'o');
    ASTIA_CHECK(device.name()[15] == '\0');
}

ASTIA_TEST(device_span_adapters_reject_u32_overflow) {
    test_device      device("bounded");
    const astia::usz oversized = static_cast<astia::usz>(~astia::u32{0}) + 1;

    ASTIA_CHECK(device.read(astia::span<astia::u8>(nullptr, oversized), 0) == -EINVAL);
    ASTIA_CHECK(device.write(astia::span<const astia::u8>(nullptr, oversized), 0) ==
                -EINVAL);
}

ASTIA_TEST(device_file_services_a_parked_completion) {
    queue_device device;

    astia::dev::device_file file(&device);

    astia::u8                     buffer[4]{};
    const astia::fs::buffer       entry{buffer, sizeof buffer};
    astia::core::task<astia::i64> task =
        file.readv(astia::span<const astia::fs::buffer>(&entry, 1), 0,
                   astia::core::cltoken{}, false);

    ASTIA_CHECK(task.resume());
    ASTIA_CHECK(!task.done());
    ASTIA_CHECK(!file.pending().empty());

    device.ready = true;

    file.service_ready();
    astia::core::drain_resumes();
    ASTIA_CHECK(task.done());
    ASTIA_CHECK(!task.failed());
    ASTIA_CHECK(task.value() != nullptr && *task.value() == 4);
    ASTIA_CHECK(buffer[0] == 0x5a);
}

ASTIA_TEST(device_file_blkcache_wake_does_not_reenter_under_cache_lock) {
    astia::core::detail::reset_resume_queues_for_test();

    parking_blkdev device;

    astia::dev::device_file file(&device);

    astia::u8                     first_buffer[1]{};
    astia::u8                     second_buffer[1]{};
    const astia::fs::buffer       first_entry{first_buffer, sizeof first_buffer};
    const astia::fs::buffer       second_entry{second_buffer, sizeof second_buffer};
    astia::core::task<astia::i64> loader =
        file.readv(astia::span<const astia::fs::buffer>(&first_entry, 1), 0,
                   astia::core::cltoken{}, false);
    astia::core::task<astia::i64> waiter =
        file.readv(astia::span<const astia::fs::buffer>(&second_entry, 1), 1,
                   astia::core::cltoken{}, false);

    ASTIA_CHECK(loader.resume());
    ASTIA_CHECK(!loader.done());
    ASTIA_CHECK(device.parks == 1);
    ASTIA_CHECK(!file.pending().empty());

    ASTIA_CHECK(waiter.resume());
    ASTIA_CHECK(!waiter.done());

    device.park_reads = false;

    file.service_ready();

    while (!loader.done() || !waiter.done()) {
        if (astia::core::drain_resumes() == 0)
            break;
    }

    ASTIA_CHECK(astia::core::initialize_resume_queues() == astia::core::init_error::none);

    ASTIA_CHECK(loader.done() && !loader.failed());
    ASTIA_CHECK(loader.value() != nullptr && *loader.value() == 1);
    ASTIA_CHECK(first_buffer[0] == 'a');

    ASTIA_CHECK(waiter.done() && !waiter.failed());
    ASTIA_CHECK(waiter.value() != nullptr && *waiter.value() == 1);
    ASTIA_CHECK(second_buffer[0] == 'b');
}

ASTIA_TEST(request_queue_orders_parked_requests_by_submission) {
    ordering_target target;

    astia::u8 buffer_a[4]{};
    astia::u8 buffer_b[4]{};

    auto completion_a = astia::mm::uptr<astia::core::completion<astia::i64>>(
        new astia::core::completion<astia::i64>());
    auto completion_b = astia::mm::uptr<astia::core::completion<astia::i64>>(
        new astia::core::completion<astia::i64>());

    auto* completion_a_ptr = completion_a.get();
    auto* completion_b_ptr = completion_b.get();

    auto* operation_a = new astia::io::operation(
        buffer_a, sizeof buffer_a, 0, astia::io::direction::input,
        static_cast<astia::mm::uptr<astia::core::completion<astia::i64>>&&>(
            completion_a));
    auto* operation_b = new astia::io::operation(
        buffer_b, sizeof buffer_b, 0, astia::io::direction::input,
        static_cast<astia::mm::uptr<astia::core::completion<astia::i64>>&&>(
            completion_b));

    operation_a->heap_owned(true);
    operation_b->heap_owned(true);

    auto& request_a = operation_a->request();
    auto& request_b = operation_b->request();

    // A is accepted by the device first, but its submitter is preempted
    // before it can park.  B then arrives, sees the single device slot busy,
    // and parks first.
    ASTIA_CHECK(request_a.park_device());
    ASTIA_CHECK(request_a.begin_device());
    ASTIA_CHECK(target.submit(request_a) == 0);
    request_a.end_device();

    ASTIA_CHECK(request_b.park_device());
    ASTIA_CHECK(request_b.begin_device());
    ASTIA_CHECK(target.submit(request_b) == -EBUSY);
    request_b.end_device();

    ASTIA_CHECK(target.pending().park(request_b));
    ASTIA_CHECK(target.pending().park(request_a));

    // Service must drive A before B even though B entered the queue first.
    target.service_ready();

    ASTIA_CHECK(completion_a_ptr->done());
    ASTIA_CHECK(completion_b_ptr->done());

    auto result_a = completion_a_ptr->await_resume();
    auto result_b = completion_b_ptr->await_resume();

    ASTIA_CHECK(result_a && result_a.value == static_cast<astia::i64>(sizeof buffer_a));
    ASTIA_CHECK(result_b && result_b.value == static_cast<astia::i64>(sizeof buffer_b));

    operation_a->release_owner();
    operation_b->release_owner();
}

ASTIA_TEST(request_queue_reinserts_incomplete_by_submission) {
    requeue_ordering_target target;

    astia::u8 buffer_a[4]{};
    astia::u8 buffer_b[8]{};

    auto completion_a = astia::mm::uptr<astia::core::completion<astia::i64>>(
        new astia::core::completion<astia::i64>());
    auto completion_b = astia::mm::uptr<astia::core::completion<astia::i64>>(
        new astia::core::completion<astia::i64>());

    auto* operation_a = new astia::io::operation(
        buffer_a, sizeof buffer_a, 0, astia::io::direction::input,
        static_cast<astia::mm::uptr<astia::core::completion<astia::i64>>&&>(
            completion_a));
    auto* operation_b = new astia::io::operation(
        buffer_b, sizeof buffer_b, 0, astia::io::direction::input,
        static_cast<astia::mm::uptr<astia::core::completion<astia::i64>>&&>(
            completion_b));

    operation_a->heap_owned(true);
    operation_b->heap_owned(true);

    auto& request_a = operation_a->request();
    auto& request_b = operation_b->request();

    ASTIA_CHECK(request_a.park_device());
    ASTIA_CHECK(request_b.park_device());

    // B is queued first and popped for driving.  While it is in submit(), the
    // earlier A arrives and parks.  B's requeue must not jump back ahead of A.
    target.to_park = &request_a;

    ASTIA_CHECK(target.pending().park(request_b));

    target.service_ready();

    ASTIA_CHECK(target.call_count == 1);
    ASTIA_CHECK(target.calls[0] == &request_b);

    target.service_ready();

    ASTIA_CHECK(target.call_count == 3);
    ASTIA_CHECK(target.calls[0] == &request_b);
    ASTIA_CHECK(target.calls[1] == &request_a);
    ASTIA_CHECK(target.calls[2] == &request_b);

    operation_a->release_owner();
    operation_b->release_owner();
}

ASTIA_TEST(request_queue_defers_other_tasks_from_direct_pump) {
    ordering_target target;

    // Submit completes immediately instead of parking the device active.
    target.accepted_once = true;

    astia::u8 buffer[4]{};

    auto completion = astia::mm::uptr<astia::core::completion<astia::i64>>(
        new astia::core::completion<astia::i64>());
    auto* completion_ptr = completion.get();

    auto* operation = new astia::io::operation(
        buffer, sizeof buffer, 0, astia::io::direction::input,
        static_cast<astia::mm::uptr<astia::core::completion<astia::i64>>&&>(completion));

    operation->heap_owned(true);

    auto waiter = [&]() -> astia::core::task<astia::i64> {
        auto result = co_await *completion_ptr;
        co_return result ? result.value : static_cast<astia::i64>(-1);
    };
    auto task = waiter();

    ASTIA_CHECK(task.resume());
    ASTIA_CHECK(!task.done());

    ASTIA_CHECK(operation->request().park_device());
    ASTIA_CHECK(target.pending().park(operation->request()));

    // A direct pump is driving `pump_root`; this request belongs to another
    // paused task, so its continuation must wait for the scheduler.
    astia::core::task_link pump_root{};
    astia::core::task_link other_root{};

    operation->request().submit_root(&other_root);

    astia::core::detail::test_pump_root = &pump_root;

    target.service_ready();

    ASTIA_CHECK(completion_ptr->done());
    ASTIA_CHECK(!task.done());

    astia::core::drain_resumes();

    ASTIA_CHECK(task.done());
    ASTIA_CHECK(!task.failed());
    ASTIA_CHECK(task.value() != nullptr && *task.value() == 4);

    astia::core::detail::test_pump_root = nullptr;

    operation->release_owner();
}

ASTIA_TEST(request_queue_has_older_is_direction_scoped) {
    ordering_target target;

    astia::u8 buffer_a[4]{};
    astia::u8 buffer_b[4]{};
    astia::u8 buffer_c[4]{};

    auto make_operation = [](astia::u8* buffer, astia::io::direction direction) {
        auto* operation = new astia::io::operation(
            buffer, 4, 0, direction,
            static_cast<astia::mm::uptr<astia::core::completion<astia::i64>>&&>(
                astia::mm::uptr<astia::core::completion<astia::i64>>(
                    new astia::core::completion<astia::i64>())));

        operation->heap_owned(true);

        return operation;
    };

    auto* operation_a = make_operation(buffer_a, astia::io::direction::input);
    auto* operation_b = make_operation(buffer_b, astia::io::direction::output);
    auto* operation_c = make_operation(buffer_c, astia::io::direction::input);

    // Tickets are assigned in submission order: a, then b, then c.
    ASTIA_CHECK(operation_a->request().park_device());
    ASTIA_CHECK(operation_b->request().park_device());
    ASTIA_CHECK(operation_c->request().park_device());

    ASTIA_CHECK(target.pending().park(operation_a->request()));

    // A fresh write is not held behind the parked read: on a full-duplex
    // target the write may be what produces the read's data.  A fresh read
    // keeps ticket order behind the parked read.
    ASTIA_CHECK(!target.pending().has_older(operation_b->request()));
    ASTIA_CHECK(target.pending().has_older(operation_c->request()));

    operation_a->request().acknowledge();
    operation_b->request().acknowledge();
    operation_c->request().acknowledge();

    operation_a->release_owner();
    operation_b->release_owner();
    operation_c->release_owner();
}

ASTIA_TEST(device_file_detach_rejects_new_operations) {
    test_device device("detachable");

    astia::dev::device_file file(&device);

    auto                 parent = astia::mm::shptr<astia::fs::file>::borrowed(&file);
    astia::fs::open_file handle(parent, astia::fs::open_file_status_flags::readwrite);

    char buffer[1]{};

    ASTIA_CHECK(handle.read(buffer, sizeof buffer, 0) == 0);
    file.detach();
    ASTIA_CHECK(handle.read(buffer, sizeof buffer, 0) == -ENODEV);
    ASTIA_CHECK(file.poll(POLLIN, 0) == POLLNVAL);
}

ASTIA_TEST(device_file_detach_cancels_parked_request_once) {
    parked_device device;

    astia::dev::device_file file(&device);

    char buffer[512]{};

    astia::core::clsource request_source;
    astia::io::request    request(request_source, buffer, sizeof buffer, 0, 0,
                                  astia::io::direction::input);

    ASTIA_CHECK(file.submit(request) == -EAGAIN);
    file.detach();
    ASTIA_CHECK(request.cancellation_requested());
    ASTIA_CHECK(request.cancellation_reason() == astia::core::cancel_reason::request);
    ASTIA_CHECK(!request.cancel_device(true));
    ASTIA_CHECK(file.submit(request) == -ENODEV);
}

ASTIA_TEST(device_file_detach_cancels_parked_operation_once) {
    parked_device device;

    astia::dev::device_file file(&device);

    char buffer[1]{};

    auto* operation =
        new astia::io::operation(buffer, sizeof buffer, 0, astia::io::direction::input);

    operation->heap_owned(true);

    auto& request = operation->request();

    ASTIA_CHECK(request.stable());
    ASTIA_CHECK(request.park_device());
    ASTIA_CHECK(file.submit(request) == 0);
    ASTIA_CHECK(device.parks == 1);

    file.detach();
    ASTIA_CHECK(request.cancellation_requested());
    ASTIA_CHECK(request.cancellation_reason() == astia::core::cancel_reason::detach);
    ASTIA_CHECK(file.quiescent());

    operation->release_owner();
    ASTIA_CHECK(request.cancellation_requested());
    request.acknowledge();
}

ASTIA_TEST(device_file_refuses_to_park_a_stack_operation) {
    parked_device device;

    astia::dev::device_file file(&device);

    std::atomic<bool> quiesced{false};

    {
        char buffer[8]{};

        astia::io::operation operation(buffer, sizeof buffer, 0,
                                       astia::io::direction::input);

        auto& request = operation.request();

        ASTIA_CHECK(!request.stable());
        ASTIA_CHECK(request.park_device());

        // The device parks, but the operation lives on this stack frame: the
        // file must refuse to keep it and cancel it before returning.
        ASTIA_CHECK(file.submit(request) == -EAGAIN);
        ASTIA_CHECK(device.parks == 1);
        ASTIA_CHECK(request.cancellation_requested());
        ASTIA_CHECK(request.cancellation_reason() == astia::core::cancel_reason::request);
    }

    // The submitting scope is gone.  Nothing may point into it, so the file
    // holds no entry and reaches quiescence without touching the dead frame.
    file.detach();

    ASTIA_CHECK(file.quiescent());
    ASTIA_CHECK(file.arm_quiescence_handler(mark_quiesced, &quiesced, 1));
    ASTIA_CHECK(quiesced.load(std::memory_order_acquire));
}

ASTIA_TEST(open_file_sync_read_on_a_parking_device_leaves_nothing_behind) {
    queue_device device;

    astia::dev::device_file file(&device);

    auto                 parent = astia::mm::shptr<astia::fs::file>::borrowed(&file);
    astia::fs::open_file handle(parent, astia::fs::open_file_status_flags::readwrite);

    char buffer[4]{};

    // The synchronous adapter builds its operation on this frame; the device
    // parks it, so the adapter returns -EAGAIN and its frame goes away.
    ASTIA_CHECK(handle.read(buffer, sizeof buffer, 0) == -EAGAIN);

    device.ready = true;

    // A readiness pass and a detach both walk the device's parked state; with
    // the adapter's frame gone, neither may reach it.
    file.service_ready();
    file.detach();

    ASTIA_CHECK(file.quiescent());
}

ASTIA_TEST(device_file_parked_request_outlives_its_submitting_scope) {
    queue_device device;

    astia::dev::device_file file(&device);

    char buffer[4]{};

    // `engine_slot` models the ring's parked-operation slot, which keeps the
    // submitting engine's reference; the function frame that built the
    // request is gone by the time it returns.
    astia::io::operation* engine_slot = nullptr;

    auto* operation =
        new astia::io::operation(buffer, sizeof buffer, 0, astia::io::direction::input);

    operation->heap_owned(true);

    engine_slot = operation;

    {
        auto& submitted = operation->request();

        ASTIA_CHECK(submitted.stable());
        ASTIA_CHECK(submitted.park_device());
        ASTIA_CHECK(file.submit(submitted) == 0);
        ASTIA_CHECK(!submitted.complete());
    }

    device.ready = true;

    ASTIA_CHECK(file.submit(engine_slot->request()) == static_cast<long>(sizeof buffer));
    ASTIA_CHECK(!engine_slot->request().cancellation_requested());
    ASTIA_CHECK(buffer[0] == 0x5a);

    engine_slot->request().acknowledge();
    engine_slot->release_owner();
}

ASTIA_TEST(device_file_cancelled_parked_request_releases_its_entry) {
    parked_device device;

    astia::dev::device_file file(&device);

    char buffer[1]{};

    auto* operation =
        new astia::io::operation(buffer, sizeof buffer, 0, astia::io::direction::input);

    operation->heap_owned(true);

    auto& request = operation->request();

    ASTIA_CHECK(request.park_device());
    ASTIA_CHECK(file.submit(request) == 0);

    operation->release_owner();
    ASTIA_CHECK(request.cancellation_requested());
    ASTIA_CHECK(request.cancellation_reason() == astia::core::cancel_reason::owner);

    request.acknowledge();

    // The engine's next drive of a cancelled request drops the entry, and with
    // it the last reference to the operation.
    ASTIA_CHECK(file.submit(request) == -ECANCELED);

    file.detach();
    ASTIA_CHECK(file.quiescent());
}

ASTIA_TEST(device_file_cancel_releases_a_parked_entry_without_a_redrive) {
    parked_device device;

    astia::dev::device_file file(&device);

    char buffer[1]{};

    auto* operation =
        new astia::io::operation(buffer, sizeof buffer, 0, astia::io::direction::input);

    operation->heap_owned(true);

    auto& request = operation->request();

    ASTIA_CHECK(request.park_device());
    ASTIA_CHECK(file.submit(request) == 0);
    ASTIA_CHECK(file.pending_requests() == 1);

    ASTIA_CHECK(request.cancel_device(false, astia::core::cancel_reason::owner));
    request.acknowledge();
    file.cancel(request);

    // The cancel itself released the entry and its counted reference; no
    // submit() re-drive ran.
    ASTIA_CHECK(file.pending_requests() == 0);

    operation->release_owner();
    file.detach();
    ASTIA_CHECK(file.quiescent());
}

ASTIA_TEST(device_file_cancel_then_redrive_releases_exactly_once) {
    parked_device device;

    astia::dev::device_file file(&device);

    char buffer[1]{};

    auto* operation =
        new astia::io::operation(buffer, sizeof buffer, 0, astia::io::direction::input);

    operation->heap_owned(true);

    auto& request = operation->request();

    ASTIA_CHECK(request.park_device());
    ASTIA_CHECK(file.submit(request) == 0);
    ASTIA_CHECK(file.pending_requests() == 1);

    ASTIA_CHECK(request.cancel_device(false, astia::core::cancel_reason::owner));
    request.acknowledge();
    file.cancel(request);
    ASTIA_CHECK(file.pending_requests() == 0);

    // A later drive still reports the cancellation, but must not release a
    // second time or re-introduce the entry.
    ASTIA_CHECK(file.submit(request) == -ECANCELED);
    ASTIA_CHECK(file.pending_requests() == 0);

    operation->release_owner();
    file.detach();
    ASTIA_CHECK(file.quiescent());
}

ASTIA_TEST(device_file_cancelled_parked_requests_return_to_baseline) {
    parked_device device;

    astia::dev::device_file file(&device);

    constexpr astia::u32 iterations = 80;

    for (astia::u32 i = 0; i < iterations; ++i) {
        auto* operation =
            new astia::io::operation(nullptr, 0, 0, astia::io::direction::input);

        operation->heap_owned(true);

        auto& request = operation->request();

        ASTIA_CHECK(request.park_device());
        ASTIA_CHECK(file.submit(request) == 0);
        ASTIA_CHECK(file.pending_requests() == 1);

        ASTIA_CHECK(request.cancel_device(false, astia::core::cancel_reason::request));
        request.acknowledge();
        file.cancel(request);
        ASTIA_CHECK(file.pending_requests() == 0);

        operation->release_owner();
    }

    // More cancelled entries than max_pending_requests were reclaimed, so a
    // fresh park has room instead of failing with the old -EBUSY saturation.
    auto* fresh = new astia::io::operation(nullptr, 0, 0, astia::io::direction::input);

    fresh->heap_owned(true);

    auto& request = fresh->request();

    ASTIA_CHECK(request.park_device());
    ASTIA_CHECK(file.submit(request) == 0);
    ASTIA_CHECK(file.pending_requests() == 1);

    ASTIA_CHECK(request.cancel_device(false, astia::core::cancel_reason::request));
    request.acknowledge();
    file.cancel(request);
    ASTIA_CHECK(file.pending_requests() == 0);

    fresh->release_owner();
    file.detach();
    ASTIA_CHECK(file.quiescent());
}

ASTIA_TEST(device_file_refuses_a_saturated_parked_queue) {
    parked_device device;

    astia::dev::device_file file(&device);

    constexpr astia::u32  capacity = 64;
    astia::io::operation* operations[capacity]{};

    astia::u32 tracked = 0;

    for (; tracked < capacity; ++tracked) {
        auto* operation =
            new astia::io::operation(nullptr, 0, 0, astia::io::direction::input);

        operation->heap_owned(true);

        auto& request = operation->request();

        ASTIA_CHECK(request.park_device());
        ASTIA_CHECK(file.submit(request) == 0);

        operations[tracked] = operation;
    }

    auto* overflow = new astia::io::operation(nullptr, 0, 0, astia::io::direction::input);

    overflow->heap_owned(true);

    auto& refused = overflow->request();

    ASTIA_CHECK(refused.park_device());
    ASTIA_CHECK(file.submit(refused) == -EBUSY);
    ASTIA_CHECK(!refused.cancellation_requested());

    for (astia::u32 i = 0; i < tracked; ++i) {
        auto& request = operations[i]->request();

        operations[i]->release_owner();
        request.acknowledge();
        ASTIA_CHECK(file.submit(request) == -ECANCELED);
    }

    refused.acknowledge();
    overflow->release_owner();

    file.detach();
    ASTIA_CHECK(file.quiescent());
}

ASTIA_TEST(device_file_inline_submission_is_unchanged) {
    queue_device device;

    device.ready = true;

    astia::dev::device_file file(&device);

    char buffer[4]{};

    astia::io::operation operation(buffer, sizeof buffer, 0, astia::io::direction::input);

    auto& request = operation.request();

    ASTIA_CHECK(!request.stable());
    ASTIA_CHECK(request.park_device());
    ASTIA_CHECK(file.submit(request) == static_cast<long>(sizeof buffer));
    ASTIA_CHECK(!request.cancellation_requested());
    ASTIA_CHECK(buffer[0] == 0x5a);

    request.acknowledge();
}

ASTIA_TEST(device_file_quiescence_callback_waits_for_active_submit) {
    blocking_device device;

    astia::dev::device_file file(&device);

    char buffer[1]{};

    astia::core::clsource request_source;
    astia::io::request    request(request_source, buffer, sizeof buffer, 0, 0,
                                  astia::io::direction::input);
    std::atomic<bool>     submit_done{false};
    std::atomic<bool>     quiesced{false};

    std::thread submitter([&] {
        file.submit(request);
        submit_done.store(true, std::memory_order_release);
    });

    while (!device.entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    file.detach();
    ASTIA_CHECK(!file.quiescent());
    ASTIA_CHECK(!file.arm_quiescence_handler(mark_quiesced, &quiesced, 1));
    ASTIA_CHECK(!quiesced.load(std::memory_order_acquire));

    device.allow.store(true, std::memory_order_release);
    submitter.join();

    while (!quiesced.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    ASTIA_CHECK(submit_done.load(std::memory_order_acquire));
    ASTIA_CHECK(file.quiescent());
}

ASTIA_TEST(aio_parked_request_stays_stable_across_stretch) {
    char first[4]{};
    char second[8]{};

    auto* operation = new astia::io::operation(first, sizeof first, 0x10, 0x1234,
                                               astia::io::direction::input);

    operation->heap_owned(true);

    auto& request = operation->request();

    ASTIA_CHECK(request.stable());
    ASTIA_CHECK(request.park_device());

    const auto  stale_token = request.cancellation_token();
    auto* const address     = &request;

    request.stretch(second, sizeof second, 0x2000);

    ASTIA_CHECK(&request == address);
    ASTIA_CHECK(request.stable());
    ASTIA_CHECK(!stale_token.stale());
    ASTIA_CHECK(request.cancellation_token().valid());
    ASTIA_CHECK(request.buffer() == static_cast<void*>(second));
    ASTIA_CHECK(request.length() == sizeof second);
    ASTIA_CHECK(request.offset() == 0x2000);
    ASTIA_CHECK(request.user_data() == 0x1234);
    ASTIA_CHECK(request.direction() == astia::io::direction::input);
    operation->release_owner();
    ASTIA_CHECK(request.cancellation_requested());
    request.acknowledge();
}

ASTIA_TEST(aio_completed_parked_operation_releases_owner_once) {
    char buffer[1]{};

    astia::io::operation operation(buffer, sizeof buffer, 0, astia::io::direction::input);

    auto& request = operation.request();

    ASTIA_CHECK(request.park_device());
    ASTIA_CHECK(request.begin_device());
    request.acknowledge();
    request.end_device();
    operation.release_owner();
}

ASTIA_TEST(file_reports_only_the_contracts_it_implements) {
    dispatch_file    dispatch;
    submit_only_file submit_only;

    ASTIA_CHECK(dispatch.as_readable());
    ASTIA_CHECK(dispatch.as_writable());
    ASTIA_CHECK(!dispatch.as_pollable());
    ASTIA_CHECK(!submit_only.as_readable());
    ASTIA_CHECK(!submit_only.as_writable());
    ASTIA_CHECK(!submit_only.as_pollable());
}

ASTIA_TEST(open_file_read_and_write_use_the_submit_engine) {
    auto                 parent = astia::mm::shptr<astia::fs::file>(new dispatch_file{});
    astia::fs::open_file handle(parent, astia::fs::open_file_status_flags::readwrite);
    astia::u8            read_buffer[4]{};
    const astia::u8      write_buffer[2]{};

    ASTIA_CHECK(handle.read(read_buffer, sizeof read_buffer, 0) == sizeof read_buffer);
    ASTIA_CHECK(handle.write(write_buffer, sizeof write_buffer, 0) ==
                sizeof write_buffer);

    auto* file = static_cast<dispatch_file*>(parent.get());

    ASTIA_CHECK(file->submits == 2);
}

ASTIA_TEST(open_file_falls_back_to_submit_only_file) {
    auto parent = astia::mm::shptr<astia::fs::file>(new submit_only_file{});
    astia::fs::open_file handle(parent, astia::fs::open_file_status_flags::readwrite);
    astia::u8            buffer[3]{};

    ASTIA_CHECK(handle.read(buffer, sizeof buffer, 0) == sizeof buffer);

    auto* submitter = static_cast<submit_only_file*>(parent.get());

    ASTIA_CHECK(submitter->calls == 1);
    // The adapter submits through a stack operation: it can complete inline,
    // but it has no managed lifetime, so it may never be parked.
    ASTIA_CHECK(!submitter->stable);
    ASTIA_CHECK(submitter->direction == astia::io::direction::input);
}

ASTIA_TEST(open_file_append_writes_are_contiguous) {
    auto                 parent = astia::mm::shptr<astia::fs::file>(new memory_file{});
    astia::fs::open_file handle(parent, astia::fs::open_file_status_flags::append);
    const astia::u8      first[3]{'a', 'b', 'c'};
    const astia::u8      second[2]{'d', 'e'};

    ASTIA_CHECK(handle.write(first, sizeof first, astia::fs::offset_current) ==
                static_cast<long>(sizeof first));
    ASTIA_CHECK(handle.write(second, sizeof second, astia::fs::offset_current) ==
                static_cast<long>(sizeof second));

    auto* node = static_cast<memory_file*>(parent.get());

    ASTIA_CHECK(node->length() == 5);
    ASTIA_CHECK(node->byte(0) == 'a');
    ASTIA_CHECK(node->byte(1) == 'b');
    ASTIA_CHECK(node->byte(2) == 'c');
    ASTIA_CHECK(node->byte(3) == 'd');
    ASTIA_CHECK(node->byte(4) == 'e');
}

ASTIA_TEST(open_file_append_partial_write_releases_its_tail) {
    auto* node = new memory_file{};

    node->max_write = 2;

    auto                 parent = astia::mm::shptr<astia::fs::file>(node);
    astia::fs::open_file handle(parent, astia::fs::open_file_status_flags::append);
    const astia::u8      first[5]{'a', 'b', 'c', 'd', 'e'};
    const astia::u8      second[2]{'X', 'Y'};

    ASTIA_CHECK(handle.write(first, sizeof first, astia::fs::offset_current) == 2);
    ASTIA_CHECK(handle.write(second, sizeof second, astia::fs::offset_current) == 2);

    ASTIA_CHECK(node->length() == 4);
    ASTIA_CHECK(node->byte(0) == 'a');
    ASTIA_CHECK(node->byte(1) == 'b');
    ASTIA_CHECK(node->byte(2) == 'X');
    ASTIA_CHECK(node->byte(3) == 'Y');
}

ASTIA_TEST(open_file_append_writev_writes_are_contiguous) {
    auto                    parent = astia::mm::shptr<astia::fs::file>(new memory_file{});
    astia::fs::open_file    handle(parent, astia::fs::open_file_status_flags::append);
    astia::u8               first[3]{'a', 'b', 'c'};
    astia::u8               second[2]{'d', 'e'};
    const astia::fs::buffer buffers[2]{{first, sizeof first}, {second, sizeof second}};

    auto task = handle.writev(astia::span<const astia::fs::buffer>(buffers, 2),
                              astia::fs::offset_current);

    ASTIA_CHECK(task.resume());
    ASTIA_CHECK(task.done());
    ASTIA_CHECK(!task.failed());
    ASTIA_CHECK(task.value() != nullptr && *task.value() == 5);

    auto* node = static_cast<memory_file*>(parent.get());

    ASTIA_CHECK(node->length() == 5);
    ASTIA_CHECK(node->byte(0) == 'a');
    ASTIA_CHECK(node->byte(1) == 'b');
    ASTIA_CHECK(node->byte(2) == 'c');
    ASTIA_CHECK(node->byte(3) == 'd');
    ASTIA_CHECK(node->byte(4) == 'e');
}
