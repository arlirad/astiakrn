#include <astia/di/context.hpp>
#include <astia/log.hpp>
#include <astia/net.hpp>
#include <astia/net/bus.hpp>
#include <astia/net/driver.hpp>
#include <astia/net/link.hpp>
#include <astia/net/neighbour.hpp>
#include <astia/net/netdev.hpp>
#include <astia/net/registry.hpp>
#include <astia/net/route.hpp>
#include <astia/net/socket_address.hpp>

#include "support/address_helper_host.hpp"
#include "support/di_context.hpp"
#include "support/timer_host.hpp"
#include <condition_variable>

#include <array>
#include <atomic>
#include <barrier>
#include <cassert>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>

namespace astia::core {
    bool schedule_resume(std::coroutine_handle<>, astia::u64) {
        return false;
    }

    void cancel_resume(std::coroutine_handle<>, astia::u64) {}
} // namespace astia::core

// The net core logs device registration and link attach; host tests do not
// link the console writer, so only the record sink and prefix need stubs here.
namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, astia::u32) {}

    void emit(level, const char*, astia::u32) {}
} // namespace astia::log::detail

namespace {
    struct tracker {
        int recycled    = 0;
        int reclaimed   = 0;
        int last_status = 0;
    };

    void recycle(void* context, int status) {
        auto& value = *static_cast<tracker*>(context);

        ++value.recycled;

        value.last_status = status;
    }

    void reclaim_tx(void* context, const astia::net::tx_request*, int status) {
        auto& value = *static_cast<tracker*>(context);

        ++value.reclaimed;

        value.last_status = status;
    }

    struct concurrent_tracker {
        std::atomic<unsigned> reclaimed{0};
    };

    void reclaim_concurrent(void* context, const astia::net::tx_request*, int) {
        static_cast<concurrent_tracker*>(context)->reclaimed.fetch_add(
            1, std::memory_order_relaxed);
    }

    struct callback_tracker {
        astia::net::tx_path<4, 4>* path = nullptr;
        unsigned                   ids[8]{};
        int                        statuses[8]{};
        unsigned                   count           = 0;
        unsigned                   poll_calls      = 0;
        unsigned                   nested_reclaims = 0;
    };

    void reentering_reclaim(void* context, const astia::net::tx_request* request,
                            int status) {
        auto& tracker = *static_cast<callback_tracker*>(context);

        ++tracker.poll_calls;

        tracker.nested_reclaims += tracker.path->poll();
        tracker.ids[tracker.count]      = request->length;
        tracker.statuses[tracker.count] = status;

        ++tracker.count;
    }

    astia::net::tx_request make_tx_request(astia::u8& byte, astia::u32 id) {
        astia::net::tx_request request{};

        request.data    = &byte;
        request.length  = id;
        request.cookie  = &byte;
        request.reclaim = reentering_reclaim;

        return request;
    }

    struct kick_ordering {
        std::mutex              mutex;
        std::condition_variable gate;
        bool                    release_kick         = false;
        bool                    reset_done           = false;
        unsigned                kicks                = 0;
        unsigned                completed            = 0;
        unsigned                quiesces             = 0;
        unsigned                completed_at_quiesce = 0;
    };

    void ordered_kick(void* context) {
        auto& ordering = *static_cast<kick_ordering*>(context);

        std::unique_lock lock(ordering.mutex);

        ++ordering.kicks;

        ordering.gate.notify_all();
        ordering.gate.wait(lock, [&ordering] { return ordering.release_kick; });

        ++ordering.completed;

        ordering.gate.notify_all();
    }

    void ordered_quiesce(void* context) {
        auto& ordering = *static_cast<kick_ordering*>(context);

        std::lock_guard guard(ordering.mutex);

        ++ordering.quiesces;

        ordering.completed_at_quiesce = ordering.completed;

        ordering.gate.notify_all();
    }

    struct send_reclaim {
        std::atomic<unsigned> reclaimed{0};
        std::atomic<int>      status{0};
    };

    void count_reclaim(void* context, const astia::net::tx_request*, int status) {
        auto& state = *static_cast<send_reclaim*>(context);

        state.reclaimed.fetch_add(1, std::memory_order_relaxed);
        state.status.store(status, std::memory_order_relaxed);
    }

    struct send_ordering {
        astia::net::tx_path<4, 4>* path = nullptr;
        std::mutex                 mutex;
        std::condition_variable    gate;
        bool                       quiesce_entered = false;
        bool                       release_quiesce = false;
        bool                       inflight        = false;
        unsigned                   kicks           = 0;
        unsigned                   sent            = 0;
        unsigned                   quiesces        = 0;
        unsigned                   aborted         = 0;
        astia::net::tx_request     inflight_request{};
        astia::net::tx_request     last_sent{};
    };

    void sending_kick(void* context) {
        auto& ordering = *static_cast<send_ordering*>(context);

        astia::net::tx_request request{};

        while (ordering.path->dequeue(request)) {
            std::lock_guard guard(ordering.mutex);

            ++ordering.kicks;
            ++ordering.sent;

            ordering.inflight         = true;
            ordering.inflight_request = request;
            ordering.last_sent        = request;
        }
    }

    void sending_quiesce(void* context) {
        auto& ordering = *static_cast<send_ordering*>(context);

        {
            std::lock_guard guard(ordering.mutex);

            ++ordering.quiesces;

            if (ordering.inflight) {
                ordering.path->abort_inflight(ordering.inflight_request, -ECANCELED);

                ordering.inflight = false;

                ++ordering.aborted;
            }

            ordering.quiesce_entered = true;

            ordering.gate.notify_all();
        }

        std::unique_lock lock(ordering.mutex);

        ordering.gate.wait(lock, [&ordering] { return ordering.release_quiesce; });
    }

    struct fake_link final : astia::net::link {
        astia::net::address     address{};
        astia::net::packet_view last{};
        int                     received   = 0;
        astia::net::link_kind   kind_value = astia::net::link_kind::ethernet;

        astia::net::link_kind kind() const override {
            return kind_value;
        }

        astia::net::hardware_type hardware() const override {
            return astia::net::hardware_type::ethernet;
        }

        const astia::net::address& local_address() const override {
            return address;
        }

        astia::core::task<void> send(const astia::net::address&, astia::net::protocol_id,
                                     astia::span<const astia::u8>,
                                     astia::core::cltoken) override {
            co_return astia::error_t::enone;
        }

        void rx(astia::net::packet_view view) override {
            ++received;
            last = view;
        }
    };

    struct barrier_awaiter {
        std::barrier<>& gate;

        bool await_ready() const noexcept {
            return false;
        }

        bool await_suspend(std::coroutine_handle<>) const noexcept {
            gate.arrive_and_wait();

            return false;
        }

        void await_resume() const noexcept {}
    };

    struct fake_net_driver final : astia::net::driver {
        static constexpr astia::u32 max_links = 4;

        fake_link                     links[max_links];
        bool                          used[max_links]{};
        std::mutex                    mutex;
        std::barrier<>*               gate         = nullptr;
        bool                          match_result = true;
        bool                          fail_create  = false;
        mutable std::atomic<unsigned> matched{0};
        std::atomic<unsigned>         entered{0};
        std::atomic<unsigned>         created{0};
        std::atomic<unsigned>         destroyed{0};
        std::atomic<unsigned>         destroyed_now{0};

        bool match(const astia::net::netdev&) const override {
            matched.fetch_add(1, std::memory_order_relaxed);

            return match_result;
        }

        astia::core::task<astia::mm::shptr<astia::net::link>>
        create(astia::net::netdev&,
               const astia::mm::shptr<astia::net::netdev>&) override {
            entered.fetch_add(1, std::memory_order_relaxed);

            if (gate != nullptr)
                co_await barrier_awaiter{*gate};

            if (fail_create)
                co_return astia::mm::shptr<astia::net::link>{};

            std::lock_guard guard(mutex);

            for (astia::u32 i = 0; i < max_links; ++i) {
                if (used[i])
                    continue;

                used[i] = true;

                created.fetch_add(1, std::memory_order_relaxed);

                co_return astia::mm::shptr<astia::net::link>::borrowed(&links[i]);
            }

            co_return astia::mm::shptr<astia::net::link>{};
        }

        astia::core::task<void> destroy(astia::net::link& value) override {
            {
                std::lock_guard guard(mutex);

                for (astia::u32 i = 0; i < max_links; ++i) {
                    if (&links[i] != &value || !used[i])
                        continue;

                    used[i] = false;

                    destroyed.fetch_add(1, std::memory_order_relaxed);

                    break;
                }
            }

            co_return astia::error_t::enone;
        }

        void destroy_now(astia::net::link& value) override {
            std::lock_guard guard(mutex);

            for (astia::u32 i = 0; i < max_links; ++i) {
                if (&links[i] != &value || !used[i])
                    continue;

                used[i] = false;

                destroyed_now.fetch_add(1, std::memory_order_relaxed);

                break;
            }
        }
    };

    struct fake_discoverer final : astia::net::discoverer {
        bool supported = true;
        int  requests  = 0;

        bool supports(const astia::net::link_ref&,
                      astia::net::protocol_id) const override {
            return supported;
        }

        astia::core::task<void> discover(const astia::net::link_ref&,
                                         astia::net::protocol_id,
                                         astia::span<const astia::u8>,
                                         astia::core::cltoken) override {
            ++requests;

            co_return astia::error_t::enone;
        }
    };

    struct lifetime_probe {
        astia::net::driver_owner owner{7, 9, true};
        std::atomic<unsigned>    acquired{0};
        std::atomic<unsigned>    released{0};
        std::atomic<bool>        deny{false};
    };

    lifetime_probe* active_probe = nullptr;

    astia::net::driver_owner probe_resolve() {
        return active_probe->owner;
    }

    bool probe_acquire(astia::net::driver_owner) {
        if (active_probe->deny.load(std::memory_order_relaxed))
            return false;

        active_probe->acquired.fetch_add(1, std::memory_order_relaxed);

        return true;
    }

    void probe_release(astia::net::driver_owner) {
        active_probe->released.fetch_add(1, std::memory_order_relaxed);
    }

    struct probe_scope {
        lifetime_probe probe;

        probe_scope() {
            active_probe = &probe;

            astia::net::set_driver_lifetime_hooks(
                {&probe_resolve, &probe_acquire, &probe_release});
        }

        ~probe_scope() {
            astia::net::set_driver_lifetime_hooks({});

            active_probe = nullptr;
        }
    };

    astia::net::packet_view packet(tracker& value) {
        static const uint8_t    bytes[] = {1, 2, 3, 4};
        astia::net::packet_view result{};

        result.first       = {bytes, sizeof(bytes)};
        result.length      = sizeof(bytes);
        result.wire_length = sizeof(bytes);
        result.owner       = &value;
        result.recycle     = recycle;

        return result;
    }
} // namespace

int main() {
    astia_test::install_di_context();

    astia::core::bounded_spsc_queue<unsigned, 4> spsc;

    unsigned value = 0;

    for (unsigned i = 0; i < 4; ++i) {
        assert(spsc.push(i));
    }

    assert(!spsc.push(4));

    for (unsigned i = 0; i < 4; ++i) {
        assert(spsc.pop(value));
        assert(value == i);
    }

    assert(!spsc.pop(value));
    assert(spsc.push(5));
    assert(spsc.pop(value) && value == 5);

    astia::core::bounded_mpsc_queue<unsigned, 4> mpsc;

    for (unsigned i = 0; i < 4; ++i) {
        assert(mpsc.push(i + 10));
    }

    assert(!mpsc.push(14));

    for (unsigned i = 0; i < 4; ++i) {
        assert(mpsc.pop(value));
        assert(value == i + 10);
    }

    tracker rx{};

    astia::net::netdev device("hostnet", &rx);

    fake_link link;

    auto link_ref = astia::mm::shptr<astia::net::link>::borrowed(&link);

    assert(device.attach(link_ref));

    auto view = packet(rx);

    device.dispatch_rx(view);
    assert(link.received == 1);
    assert(rx.recycled == 0);

    astia::net::recycle(view);
    assert(rx.recycled == 1);

    device.detach();
    assert(device.attached() == nullptr);

    const astia::u8 mac[6] = {1, 2, 3, 4, 5, 6};
    astia_sockaddr  wire{};

    wire.family = AF_PACKET;
    wire.len    = 2 + sizeof mac;

    for (astia::u32 i = 0; i < sizeof mac; ++i) {
        wire.data[i] = mac[i];
    }

    const auto decoded = astia::mapper<astia::net::address, astia_sockaddr>::from(wire);

    assert(decoded.has_value);
    assert(decoded.value.family == astia::net::address_family::packet);
    assert(decoded.value.length == 6);

    const auto encoded =
        astia::mapper<astia_sockaddr, astia::net::address>::from(decoded.value);

    assert(encoded.has_value);
    assert(encoded.value.len == 8 && encoded.value.family == AF_PACKET);

    int shared_value = 7;

    {
        auto strong = astia::mm::shptr<int>::borrowed(&shared_value);
        auto weak   = strong.weak();

        assert(!weak.expired());

        {
            auto locked = weak.lock();

            assert(locked);
            assert(locked.get() == &shared_value);
        }

        strong = {};

        assert(weak.expired());
        assert(!weak.lock());
    }

    astia::net::tx_path<2, 2> tx(&rx);

    astia::net::tx_request request{};
    uint8_t                data = 0;

    request.data    = &data;
    request.length  = 1;
    request.cookie  = &rx;
    request.reclaim = reclaim_tx;

    assert(tx.submit(request) == 0);
    assert(tx.submit(request) == 0);
    assert(tx.submit(request) == -EAGAIN);

    astia::net::tx_request active{};

    assert(tx.dequeue(active));
    assert(tx.complete(active, 0));
    assert(tx.poll() == 1);
    assert(rx.reclaimed == 1 && rx.last_status == 0);
    assert(tx.cancel(request));
    assert(rx.reclaimed == 2 && rx.last_status == -ECANCELED);
    tx.reset();
    assert(tx.generation() == 2);
    assert(!tx.complete(active, 0));

    device.set_generation(7);
    assert(device.generation() == 7);
    assert(device.tx().generation() == 7);

    astia::net::tx_request public_request{};

    public_request.data    = &data;
    public_request.length  = 1;
    public_request.reclaim = reclaim_tx;

    assert(device.tx().submit(public_request) == 0);
    assert(device.tx().dequeue(active));
    assert(device.tx().complete(active, 0));
    assert(device.tx().poll() == 1);
    assert(rx.reclaimed == 3 && rx.last_status == 0);

    {
        astia::net::registry registry;
        astia::net::netdev   malformed(nullptr);

        assert(!malformed.valid());
        assert(!registry.register_device(malformed));
        assert(registry.register_device(device));
        assert(registry.register_device(device));
        assert(registry.count() == 1);
        assert(registry.index_of(device) == 1);

        astia::net::netdev duplicate("hostnet");

        assert(!registry.register_device(duplicate));
        assert(!registry.unregister_device(duplicate));
        assert(registry.count() == 1);

        assert(registry.unregister_device(device));
        assert(!registry.unregister_device(device));
        assert(registry.count() == 0);
        assert(registry.at(0) == nullptr);

        assert(registry.register_device(device));
        assert(registry.count() == 1);
        assert(registry.index_of(device) == 1);
        assert(registry.unregister_device(device));
    }

    {
        // Concurrent writers plus a snapshot reader: every view is a
        // complete table, with a name mapping to at most one entry.
        constexpr unsigned device_total = 6;
        constexpr unsigned rounds       = 300;

        astia::net::registry registry;

        std::array<astia::net::netdev*, device_total> devices{};
        std::array<astia::net::netdev*, device_total> entries{};

        for (unsigned i = 0; i < device_total; ++i) {
            char name[16]{};

            name[0] = 'r';
            name[1] = static_cast<char>('0' + i);
            name[2] = '\0';

            devices[i] = new astia::net::netdev(name);

            entries[i] = devices[i];
        }

        std::barrier<>        start(device_total + 2);
        std::atomic<bool>     done{false};
        std::atomic<unsigned> failures{0};

        std::array<std::thread, device_total> writers{};

        for (unsigned i = 0; i < device_total; ++i) {
            writers[i] = std::thread([&, i] {
                start.arrive_and_wait();

                for (unsigned round = 0; round < rounds; ++round) {
                    if (!registry.register_device(*entries[i]))
                        failures.fetch_add(1, std::memory_order_relaxed);

                    if (!registry.unregister_device(*entries[i]))
                        failures.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }

        std::thread observer([&] {
            start.arrive_and_wait();

            while (!done.load(std::memory_order_acquire)) {
                const astia::net::registry::reader view{registry};

                if (view.count() > device_total)
                    failures.fetch_add(1, std::memory_order_relaxed);

                for (unsigned i = 0; i < view.count(); ++i) {
                    astia::net::netdev* current = view.at(i);

                    if (current == nullptr || view.index_of(*current) != i + 1)
                        failures.fetch_add(1, std::memory_order_relaxed);

                    for (unsigned j = 0; j < i; ++j) {
                        if (view.at(j) == current ||
                            (view.at(j) != nullptr &&
                             std::strcmp(view.at(j)->name(), current->name()) == 0))
                            failures.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
        });

        start.arrive_and_wait();

        for (std::thread& writer : writers) {
            writer.join();
        }

        done.store(true, std::memory_order_release);

        observer.join();

        assert(failures.load(std::memory_order_relaxed) == 0);
        assert(registry.count() == 0);

        for (astia::net::netdev* device_entry : devices) {
            delete device_entry;
        }
    }

    {
        // A snapshot pinned before a removal keeps its complete entry until
        // it is released; unregister quiesces behind it before returning.
        astia::net::registry registry;
        astia::net::netdev   held_device("quiesce0");

        assert(registry.register_device(held_device));

        std::atomic<bool> removing{false};
        std::thread       remover;

        {
            const astia::net::registry::reader held{registry};

            remover = std::thread([&] {
                removing.store(true, std::memory_order_release);

                assert(registry.unregister_device(held_device));
            });

            while (!removing.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }

            assert(held.count() == 1);
            assert(held.at(0) == &held_device);
            assert(held.index_of(held_device) == 1);
        }

        remover.join();

        assert(registry.count() == 0);
    }

    concurrent_tracker concurrent{};

    astia::net::tx_path<32, 32> concurrent_path(&concurrent);

    std::atomic<bool>     producer_done{false};
    std::atomic<unsigned> accepted{0};

    std::thread producer([&] {
        uint8_t byte = 0;

        for (unsigned i = 0; i < 512; ++i) {
            astia::net::tx_request item{};

            item.data    = &byte;
            item.length  = 1;
            item.reclaim = reclaim_concurrent;

            while (concurrent_path.submit(item) == -EAGAIN) {
                std::this_thread::yield();
            }

            accepted.fetch_add(1, std::memory_order_relaxed);
        }

        producer_done.store(true, std::memory_order_release);
    });
    std::thread consumer([&] {
        unsigned consumed = 0;

        astia::net::tx_request item{};

        while (!producer_done.load(std::memory_order_acquire) ||
               consumed != accepted.load(std::memory_order_acquire)) {
            if (!concurrent_path.dequeue(item)) {
                std::this_thread::yield();
                continue;
            }

            while (!concurrent_path.complete(item, 0)) {
                std::this_thread::yield();
            }

            ++consumed;
            concurrent_path.poll();
        }

        concurrent_path.poll();
    });

    producer.join();
    consumer.join();
    assert(concurrent.reclaimed.load(std::memory_order_relaxed) == accepted.load());

    concurrent_tracker reset_tracker{};

    astia::net::tx_path<32, 8> reset_path(&reset_tracker);

    std::atomic<bool>     reset_producer_done{false};
    std::atomic<unsigned> reset_accepted{0};

    std::thread reset_producer([&] {
        uint8_t byte = 0;

        for (unsigned i = 0; i < 512; ++i) {
            astia::net::tx_request item{};

            item.data    = &byte;
            item.length  = 1;
            item.reclaim = reclaim_concurrent;

            int result = 0;

            while ((result = reset_path.submit(item)) == -EAGAIN) {
                std::this_thread::yield();
            }

            if (result == 0)
                reset_accepted.fetch_add(1, std::memory_order_relaxed);
        }

        reset_producer_done.store(true, std::memory_order_release);
    });
    std::thread resetter([&] {
        // Drain until the producer has stopped submitting.  A fixed number of
        // resets would let the resetter exit while the producer still has
        // requests to enqueue; the bounded pending queue would then stay full
        // and the producer would spin on -EAGAIN forever.
        while (!reset_producer_done.load(std::memory_order_acquire)) {
            reset_path.reset();
            std::this_thread::yield();
        }
    });

    reset_producer.join();
    resetter.join();
    reset_path.reset();
    assert(reset_producer_done.load(std::memory_order_acquire));
    assert(reset_tracker.reclaimed.load(std::memory_order_relaxed) ==
           reset_accepted.load(std::memory_order_relaxed));

    {
        concurrent_tracker full_tracker{};

        astia::net::tx_path<4, 4> full_path(&full_tracker);

        uint8_t                byte = 0;
        astia::net::tx_request item{};

        item.data    = &byte;
        item.length  = 1;
        item.reclaim = reclaim_concurrent;

        for (unsigned i = 0; i < 4; ++i) {
            assert(full_path.submit(item) == 0);
        }

        assert(full_path.submit(item) == -EAGAIN);

        const astia::u64 full_generation = full_path.generation();

        full_path.reset();
        assert(full_path.generation() == full_generation + 1);
        assert(full_tracker.reclaimed.load() == 4);

        for (unsigned i = 0; i < 4; ++i) {
            assert(full_path.submit(item) == 0);
        }

        assert(full_path.submit(item) == -EAGAIN);
        full_path.reset();
        assert(full_tracker.reclaimed.load() == 8);

        const astia::u64 empty_generation = full_path.generation();

        full_path.reset();
        assert(full_path.generation() == empty_generation + 1);
        assert(full_tracker.reclaimed.load() == 8);
    }

    {
        // Reset must not quiesce the device while a counted submitter has
        // queued a request but not yet kicked it.  The kick runs in the
        // submitter's counted window, so reset waits for it and quiesce only
        // observes a kicked request.
        concurrent_tracker ordering_tracker{};
        kick_ordering      ordering;

        astia::net::tx_path<4, 4> path(&ordering_tracker);

        path.set_kick(&ordered_kick, &ordering);
        path.set_quiesce(&ordered_quiesce, &ordering);

        uint8_t                byte = 0;
        astia::net::tx_request item{};

        item.data    = &byte;
        item.length  = 1;
        item.reclaim = reclaim_concurrent;

        std::thread submitter([&] { assert(path.submit(item) == 0); });

        {
            std::unique_lock lock(ordering.mutex);

            ordering.gate.wait(lock, [&ordering] { return ordering.kicks == 1; });
        }

        std::thread resetter([&] {
            path.reset();

            std::lock_guard guard(ordering.mutex);

            ordering.reset_done = true;

            ordering.gate.notify_all();
        });

        bool reset_finished = false;

        {
            std::unique_lock lock(ordering.mutex);

            reset_finished =
                ordering.gate.wait_for(lock, std::chrono::milliseconds(300),
                                       [&ordering] { return ordering.reset_done; });

            ordering.release_kick = true;

            ordering.gate.notify_all();
        }

        submitter.join();
        resetter.join();

        assert(!reset_finished);
        assert(ordering.kicks == 1);
        assert(ordering.completed == 1);
        assert(ordering.quiesces == 1);
        assert(ordering.completed_at_quiesce == 1);
        assert(ordering_tracker.reclaimed.load() == 1);
    }

    {
        // A submit that arrives while reset() is quiescing is rejected and
        // ownership stays with the caller.  Once reset completes, the next
        // accepted submit is kicked and sent exactly once, with the new
        // generation.
        send_reclaim  tracker{};
        send_ordering ordering;

        astia::net::tx_path<4, 4> path(&tracker);

        ordering.path = &path;

        path.set_kick(&sending_kick, &ordering);
        path.set_quiesce(&sending_quiesce, &ordering);

        uint8_t                first_byte = 1;
        astia::net::tx_request first{};

        first.data    = &first_byte;
        first.length  = 1;
        first.reclaim = count_reclaim;

        assert(path.submit(first) == 0);
        assert(ordering.sent == 1);
        assert(ordering.inflight);

        std::thread resetter([&] { path.reset(); });

        {
            std::unique_lock lock(ordering.mutex);

            ordering.gate.wait(lock, [&ordering] { return ordering.quiesce_entered; });
        }

        uint8_t                rejected_byte = 2;
        astia::net::tx_request rejected{};

        rejected.data    = &rejected_byte;
        rejected.length  = 1;
        rejected.reclaim = count_reclaim;

        assert(path.submit(rejected) == -ECANCELED);
        assert(ordering.kicks == 1);
        assert(ordering.sent == 1);

        {
            std::lock_guard guard(ordering.mutex);

            ordering.release_quiesce = true;

            ordering.gate.notify_all();
        }

        resetter.join();

        assert(ordering.quiesces == 1);
        assert(ordering.aborted == 1);
        assert(!ordering.inflight);
        assert(tracker.reclaimed.load() == 1);
        assert(tracker.status.load() == -ECANCELED);

        const astia::u64       generation = path.generation();
        uint8_t                fresh_byte = 3;
        astia::net::tx_request fresh{};

        fresh.data    = &fresh_byte;
        fresh.length  = 1;
        fresh.reclaim = count_reclaim;

        assert(path.submit(fresh) == 0);
        assert(ordering.kicks == 2);
        assert(ordering.sent == 2);
        assert(ordering.last_sent.data == &fresh_byte);
        assert(ordering.last_sent.generation == generation);

        astia::net::tx_request drained{};

        assert(!path.dequeue(drained));
    }

    {
        // Reclaim callbacks run after the consumer lock is released, in queue
        // order, and can re-enter the path without deadlocking.
        callback_tracker cancel_tracker{};

        astia::net::tx_path<4, 4> cancel_path(&cancel_tracker);

        astia::u8 cancel_bytes[4]{};

        cancel_tracker.path = &cancel_path;

        for (astia::u32 id = 1; id <= 3; ++id) {
            assert(cancel_path.submit(make_tx_request(cancel_bytes[id],
                                                      static_cast<astia::u8>(id))) == 0);
        }

        auto cancel_request = make_tx_request(cancel_bytes[2], 2);

        assert(cancel_path.cancel(cancel_request));
        assert(cancel_tracker.count == 1);
        assert(cancel_tracker.ids[0] == 2);
        assert(cancel_tracker.statuses[0] == -ECANCELED);
        assert(cancel_tracker.poll_calls == 1);
        assert(cancel_tracker.nested_reclaims == 0);

        astia::net::tx_request retained{};

        assert(cancel_path.dequeue(retained) && retained.length == 1);
        assert(cancel_path.dequeue(retained) && retained.length == 3);
        assert(!cancel_path.dequeue(retained));
        assert(!cancel_path.cancel(cancel_request));

        callback_tracker poll_tracker{};

        astia::net::tx_path<4, 4> poll_path(&poll_tracker);

        astia::u8 poll_bytes[4]{};

        poll_tracker.path = &poll_path;

        assert(poll_path.submit(make_tx_request(poll_bytes[1], 4)) == 0);
        assert(poll_path.submit(make_tx_request(poll_bytes[2], 5)) == 0);

        astia::net::tx_request poll_first{};
        astia::net::tx_request poll_second{};

        assert(poll_path.dequeue(poll_first));
        assert(poll_path.dequeue(poll_second));
        assert(poll_path.complete(poll_first, 10));
        assert(poll_path.complete(poll_second, 20));
        assert(poll_path.poll() == 2);
        assert(poll_tracker.count == 2);
        assert(poll_tracker.ids[0] == 4 && poll_tracker.statuses[0] == 10);
        assert(poll_tracker.ids[1] == 5 && poll_tracker.statuses[1] == 20);
        assert(poll_tracker.poll_calls == 2);
        assert(poll_tracker.nested_reclaims == 0);

        callback_tracker reset_tracker{};

        astia::net::tx_path<4, 4> reset_path(&reset_tracker);

        astia::u8 reset_bytes[9]{};

        reset_tracker.path = &reset_path;

        for (astia::u32 id = 6; id <= 8; ++id) {
            assert(reset_path.submit(make_tx_request(reset_bytes[id],
                                                     static_cast<astia::u8>(id))) == 0);
        }

        astia::net::tx_request reset_first{};
        astia::net::tx_request reset_second{};

        assert(reset_path.dequeue(reset_first));
        assert(reset_path.dequeue(reset_second));
        assert(reset_path.complete(reset_first, 30));
        assert(reset_path.complete(reset_second, 40));

        const astia::u64 reset_generation = reset_path.generation();

        reset_path.reset();
        assert(reset_path.generation() == reset_generation + 1);
        assert(reset_tracker.count == 3);
        assert(reset_tracker.ids[0] == 8 && reset_tracker.statuses[0] == -ECANCELED);
        assert(reset_tracker.ids[1] == 6 && reset_tracker.statuses[1] == -ECANCELED);
        assert(reset_tracker.ids[2] == 7 && reset_tracker.statuses[2] == -ECANCELED);
        assert(reset_tracker.poll_calls == 3);
        assert(reset_tracker.nested_reclaims == 0);
    }

    {
        // Protocol addresses are attached to the link, not to a module.
        fake_link link;

        const astia::u8                    ipv4[] = {10, 0, 2, 15};
        const astia::span<const astia::u8> ipv4_span(ipv4, 4);

        assert(link.address_count() == 0);
        assert(link.assign_address(astia::net::protocol_id::ipv4, ipv4_span));
        assert(link.address_count() == 1);
        assert(link.contains_address(astia::net::protocol_id::ipv4, ipv4_span));

        // Re-assigning the same address is idempotent.
        assert(link.assign_address(astia::net::protocol_id::ipv4, ipv4_span));
        assert(link.address_count() == 1);

        const astia::u8 other[] = {10, 0, 2, 16};

        assert(!link.contains_address(astia::net::protocol_id::ipv4,
                                      astia::span<const astia::u8>(other, 4)));

        const astia::net::protocol_address* stored = link.address_at(0);

        assert(stored != nullptr);
        assert(stored->protocol == astia::net::protocol_id::ipv4);
        assert(stored->length == 4);
        assert(link.address_at(1) == nullptr);
    }

    {
        // A point-to-point link needs no neighbour discovery: the send path
        // ignores the link destination.
        fake_link link;

        link.kind_value = astia::net::link_kind::point_to_point;

        const astia::u8 target[] = {10, 0, 2, 3};

        auto resolved = astia::net::discover(link, astia::net::protocol_id::ipv4,
                                             astia::span<const astia::u8>(target, 4));

        resolved.resume();

        assert(resolved.done());
        assert(resolved.value() != nullptr);
        assert(resolved.value()->valid());
    }

    {
        // The kernel caches resolutions, retransmits on timeout, and wakes
        // waiters from learn().
        fake_link       link;
        fake_discoverer discoverer;

        astia::test::timer_reset();

        assert(astia::net::register_discoverer(discoverer));

        const astia::u8                    target[] = {10, 0, 2, 2};
        const astia::span<const astia::u8> target_span(target, 4);

        auto first =
            astia::net::discover(link, astia::net::protocol_id::ipv4, target_span);

        first.resume();

        assert(!first.done());
        assert(discoverer.requests == 1);

        for (astia::u32 attempt = 0; attempt <= astia::net::discover_max_retransmissions;
             ++attempt) {
            astia::test::timer_advance(astia::net::discover_retry_ms);
        }

        assert(first.done());
        assert(first.error() == astia::error_t::etimedout);
        assert(discoverer.requests == 1 + astia::net::discover_max_retransmissions);

        const astia::u8 mac[]    = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x02};
        const auto      resolved = astia::net::address::from_packet(mac, 6);

        auto waiting =
            astia::net::discover(link, astia::net::protocol_id::ipv4, target_span);

        waiting.resume();

        assert(!waiting.done());
        assert(discoverer.requests == 2 + astia::net::discover_max_retransmissions);

        astia::net::learn(link, astia::net::protocol_id::ipv4, target_span, resolved);

        assert(waiting.done());
        assert(waiting.value() != nullptr);
        assert(*waiting.value() == resolved);
        assert(discoverer.requests == 2 + astia::net::discover_max_retransmissions);

        // A learned entry is served from the cache without a request.
        auto cached =
            astia::net::discover(link, astia::net::protocol_id::ipv4, target_span);

        cached.resume();

        assert(cached.done());
        assert(*cached.value() == resolved);

        astia::net::forget(link);

        auto again =
            astia::net::discover(link, astia::net::protocol_id::ipv4, target_span);

        again.resume();

        assert(!again.done());

        for (astia::u32 attempt = 0; attempt <= astia::net::discover_max_retransmissions;
             ++attempt) {
            astia::test::timer_advance(astia::net::discover_retry_ms);
        }

        assert(again.done());
        assert(again.error() == astia::error_t::etimedout);

        astia::net::unregister_discoverer(discoverer);

        auto missing =
            astia::net::discover(link, astia::net::protocol_id::ipv4, target_span);

        missing.resume();

        assert(missing.done());
        assert(missing.error() == astia::error_t::enodev);

        // Cancellation is observed on the next retry.
        astia::core::clsource source;

        assert(astia::net::register_discoverer(discoverer));

        astia::test::timer_reset();
        astia::net::forget(link);

        auto canceled = astia::net::discover(link, astia::net::protocol_id::ipv4,
                                             target_span, source.token());

        canceled.resume();
        assert(!canceled.done());

        source.cancel();
        astia::test::timer_advance(astia::net::discover_retry_ms);

        assert(canceled.done());
        assert(canceled.error() == astia::error_t::ecanceled);

        astia::net::unregister_discoverer(discoverer);
    }

    {
        // A reply that arrives only after a retransmission still resolves the
        // waiter; the second request is the one being answered.
        fake_link       link;
        fake_discoverer discoverer;

        astia::test::timer_reset();
        astia::net::forget(link);

        assert(astia::net::register_discoverer(discoverer));

        const astia::u8                    late_target[] = {10, 0, 2, 3};
        const astia::span<const astia::u8> late_span(late_target, 4);
        const astia::u8 late_mac[]    = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x03};
        const auto      late_resolved = astia::net::address::from_packet(late_mac, 6);

        auto late = astia::net::discover(link, astia::net::protocol_id::ipv4, late_span);

        late.resume();

        assert(!late.done());
        assert(discoverer.requests == 1);

        astia::test::timer_advance(astia::net::discover_retry_ms);

        assert(!late.done());
        assert(discoverer.requests == 2);

        astia::net::learn(link, astia::net::protocol_id::ipv4, late_span, late_resolved);

        assert(late.done());
        assert(late.value() != nullptr);
        assert(*late.value() == late_resolved);
        assert(discoverer.requests == 2);

        astia::net::unregister_discoverer(discoverer);
        astia::net::forget(link);
    }

    {
        // Two concurrent binds rendezvous inside create() before either
        // publishes, so both pass the initial "unbound" check.  Exactly one
        // must win; the loser must not detach the winner's link.
        astia::net::netdev race_device("race0", &rx);

        fake_net_driver race_driver;

        auto registration = astia::net::register_driver(race_driver);

        registration.resume();
        assert(registration.done());
        assert(registration.error() == astia::error_t::enone);
        assert(registration.value() != nullptr && *registration.value());

        std::barrier gate{2};

        race_driver.gate = &gate;

        std::atomic<unsigned> won{0};
        std::atomic<unsigned> lost{0};

        auto bind_worker = [&] {
            auto result = astia::net::bus::bind(race_device);

            result.resume();
            assert(result.done());
            assert(result.error() == astia::error_t::enone);
            assert(result.value() != nullptr);

            if (*result.value())
                won.fetch_add(1, std::memory_order_relaxed);
            else
                lost.fetch_add(1, std::memory_order_relaxed);
        };

        std::thread first(bind_worker);
        std::thread second(bind_worker);

        first.join();
        second.join();

        race_driver.gate = nullptr;

        assert(race_driver.created.load(std::memory_order_relaxed) == 2);
        assert(won.load(std::memory_order_relaxed) == 1);
        assert(lost.load(std::memory_order_relaxed) == 1);
        assert(race_driver.destroyed.load(std::memory_order_relaxed) == 1);
        assert(race_device.attached() != nullptr);

        const astia::net::link* winner = race_device.attached();

        bool winner_live = false;

        for (astia::u32 i = 0; i < fake_net_driver::max_links; ++i) {
            if (static_cast<const astia::net::link*>(&race_driver.links[i]) == winner &&
                race_driver.used[i])
                winner_live = true;
        }

        assert(winner_live);

        std::atomic<unsigned> unbound{0};
        std::atomic<unsigned> missing{0};

        auto unbind_worker = [&] {
            auto result = astia::net::bus::unbind(race_device);

            result.resume();
            assert(result.done());

            if (result.error() == astia::error_t::enone)
                unbound.fetch_add(1, std::memory_order_relaxed);
            else if (result.error() == astia::error_t::enoent)
                missing.fetch_add(1, std::memory_order_relaxed);
        };

        std::thread third(unbind_worker);
        std::thread fourth(unbind_worker);

        third.join();
        fourth.join();

        assert(unbound.load(std::memory_order_relaxed) == 1);
        assert(missing.load(std::memory_order_relaxed) == 1);
        assert(race_device.attached() == nullptr);
        assert(race_driver.destroyed.load(std::memory_order_relaxed) == 2);
        assert(race_driver.destroyed_now.load(std::memory_order_relaxed) == 0);

        // The device is fully released, so a fresh bind must attach again
        // instead of trusting a stale binding record.
        auto rebound = astia::net::bus::bind(race_device);

        rebound.resume();
        assert(rebound.done());
        assert(rebound.error() == astia::error_t::enone);
        assert(rebound.value() != nullptr && *rebound.value());
        assert(race_device.attached() != nullptr);

        auto final_unbind = astia::net::bus::unbind(race_device);

        final_unbind.resume();
        assert(final_unbind.done());
        assert(final_unbind.error() == astia::error_t::enone);
        assert(race_device.attached() == nullptr);

        astia::net::unregister_driver_now(race_driver);
        assert(race_driver.destroyed_now.load(std::memory_order_relaxed) == 0);
    }

    {
        // Unregister while the selected driver is parked inside create().  The
        // registration is retired immediately, but the binding is never
        // published and the lease keeps the module reference alive until the
        // create() continuation has run its cleanup.
        probe_scope scope;

        astia::net::netdev device("unload0");

        fake_net_driver driver;

        auto registration = astia::net::register_driver(driver);

        registration.resume();
        assert(registration.done());
        assert(registration.error() == astia::error_t::enone);
        assert(registration.value() != nullptr && *registration.value());

        std::barrier gate{2};

        driver.gate = &gate;

        std::atomic<bool> bound{true};

        std::thread worker([&] {
            auto result = astia::net::bus::bind(device);

            result.resume();
            assert(result.done());
            assert(result.error() == astia::error_t::enone);

            bound.store(*result.value(), std::memory_order_relaxed);
        });

        while (driver.entered.load(std::memory_order_relaxed) == 0) {
            std::this_thread::yield();
        }

        assert(scope.probe.acquired.load(std::memory_order_relaxed) == 1);

        astia::net::unregister_driver_now(driver);

        assert(driver.destroyed_now.load(std::memory_order_relaxed) == 0);

        gate.arrive_and_wait();

        worker.join();

        assert(!bound.load(std::memory_order_relaxed));
        assert(device.attached() == nullptr);
        assert(driver.destroyed.load(std::memory_order_relaxed) == 1);
        assert(driver.destroyed_now.load(std::memory_order_relaxed) == 0);
        assert(scope.probe.acquired.load(std::memory_order_relaxed) == 1);
        assert(scope.probe.released.load(std::memory_order_relaxed) == 1);
    }

    {
        // Nothing in flight: unregister removes the registration and tears the
        // live binding down synchronously.  A later bind cannot reach it.
        probe_scope scope;

        astia::net::netdev device("unload1");

        fake_net_driver driver;

        auto registration = astia::net::register_driver(driver);

        registration.resume();
        assert(registration.done());
        assert(registration.value() != nullptr && *registration.value());

        auto bind = astia::net::bus::bind(device);

        bind.resume();
        assert(bind.done());
        assert(bind.value() != nullptr && *bind.value());
        assert(device.attached() != nullptr);
        assert(scope.probe.acquired.load(std::memory_order_relaxed) == 1);
        assert(scope.probe.released.load(std::memory_order_relaxed) == 1);

        astia::net::unregister_driver_now(driver);

        assert(device.attached() == nullptr);
        assert(driver.destroyed_now.load(std::memory_order_relaxed) == 1);

        auto late = astia::net::bus::bind(device);

        late.resume();
        assert(late.done());
        assert(late.value() != nullptr && !*late.value());
        assert(scope.probe.acquired.load(std::memory_order_relaxed) == 1);
        assert(scope.probe.released.load(std::memory_order_relaxed) == 1);
    }

    {
        // A create() that yields no link still releases its lease and module
        // reference exactly once.
        probe_scope scope;

        astia::net::netdev device("unload2");

        fake_net_driver driver;

        driver.fail_create = true;

        auto registration = astia::net::register_driver(driver);

        registration.resume();
        assert(registration.done());
        assert(registration.value() != nullptr && *registration.value());

        auto bind = astia::net::bus::bind(device);

        bind.resume();
        assert(bind.done());
        assert(bind.value() != nullptr && !*bind.value());
        assert(driver.matched.load(std::memory_order_relaxed) == 1);
        assert(scope.probe.acquired.load(std::memory_order_relaxed) == 1);
        assert(scope.probe.released.load(std::memory_order_relaxed) == 1);

        astia::net::unregister_driver_now(driver);
    }

    {
        // The module layer refuses a new reference once unload has quiesced
        // the image; the bus skips that driver without calling match().
        probe_scope scope;

        astia::net::netdev device("unload3");

        fake_net_driver driver;

        auto registration = astia::net::register_driver(driver);

        registration.resume();
        assert(registration.done());
        assert(registration.value() != nullptr && *registration.value());

        scope.probe.deny.store(true, std::memory_order_relaxed);

        auto bind = astia::net::bus::bind(device);

        bind.resume();
        assert(bind.done());
        assert(bind.value() != nullptr && !*bind.value());
        assert(driver.matched.load(std::memory_order_relaxed) == 0);
        assert(scope.probe.acquired.load(std::memory_order_relaxed) == 0);
        assert(scope.probe.released.load(std::memory_order_relaxed) == 0);

        scope.probe.deny.store(false, std::memory_order_relaxed);

        astia::net::unregister_driver_now(driver);
    }

    {
        // A pre-existing binding survives until the in-flight bind on another
        // device drains, then the retiring slot destroys it exactly once.
        probe_scope scope;

        astia::net::netdev first("unload4");
        astia::net::netdev second("unload5");

        fake_net_driver driver;

        auto registration = astia::net::register_driver(driver);

        registration.resume();
        assert(registration.done());
        assert(registration.value() != nullptr && *registration.value());

        auto bind_first = astia::net::bus::bind(first);

        bind_first.resume();
        assert(bind_first.done());
        assert(bind_first.value() != nullptr && *bind_first.value());

        std::barrier gate{2};

        driver.gate = &gate;

        std::atomic<bool> bound{true};

        std::thread worker([&] {
            auto result = astia::net::bus::bind(second);

            result.resume();
            assert(result.done());
            assert(result.error() == astia::error_t::enone);

            bound.store(*result.value(), std::memory_order_relaxed);
        });

        while (driver.entered.load(std::memory_order_relaxed) < 2) {
            std::this_thread::yield();
        }

        astia::net::unregister_driver_now(driver);

        assert(first.attached() != nullptr);
        assert(driver.destroyed_now.load(std::memory_order_relaxed) == 0);

        gate.arrive_and_wait();

        worker.join();

        assert(!bound.load(std::memory_order_relaxed));
        assert(second.attached() == nullptr);
        assert(first.attached() == nullptr);
        assert(driver.destroyed.load(std::memory_order_relaxed) == 1);
        assert(driver.destroyed_now.load(std::memory_order_relaxed) == 1);
        assert(scope.probe.acquired.load(std::memory_order_relaxed) == 2);
        assert(scope.probe.released.load(std::memory_order_relaxed) == 2);
    }

    {
        // Teardown invalidates the link generation, drops routes for the
        // interface, fails pending discovery, and a re-bind gets a fresh
        // identity so old handles never bind to the recycled object.
        astia::net::clear_routes();
        astia::test::timer_reset();

        astia::net::netdev device("teardown0");

        assert(astia::di::current().resolve<astia::net::registry>()->register_device(
            device));

        fake_net_driver driver;

        auto registration = astia::net::register_driver(driver);

        registration.resume();
        assert(registration.done());
        assert(registration.value() != nullptr && *registration.value());
        assert(device.attached() != nullptr);

        astia::net::link*          attached = device.attached();
        const astia::net::link_ref stale    = astia::net::link_ref::of(*attached);

        assert(astia::net::resolve_link(stale).get() == attached);

        const astia::net::link_lease old_lease = astia::net::resolve_link(stale);

        assert(old_lease);

        const astia::u8 local_bytes[4] = {10, 9, 0, 1};

        assert(attached->assign_address(
            astia::net::protocol_id::ipv4,
            astia::span<const astia::u8>(local_bytes, sizeof local_bytes), 24));

        astia::net::route table{};

        table.index =
            astia::di::current().resolve<astia::net::registry>()->index_of(device);
        table.destination = astia::net::address::from_address(
            astia::net::address_family::inet, local_bytes, sizeof local_bytes);
        table.destination_length = 24;

        assert(table.index != 0);
        assert(astia::net::add_route(table));

        const astia::u8 remote_bytes[4] = {10, 9, 0, 2};
        const auto      remote          = astia::net::address::from_address(
            astia::net::address_family::inet, remote_bytes, sizeof remote_bytes);

        const auto before = astia::net::select_route(remote);

        assert(before.has_value);
        assert(astia::net::resolve_link(before.value.egress).get() == attached);

        fake_discoverer discoverer;

        assert(astia::net::register_discoverer(discoverer));

        const astia::u8                    target_bytes[4] = {10, 9, 0, 9};
        const astia::span<const astia::u8> target_span(target_bytes, sizeof target_bytes);

        auto pending =
            astia::net::discover(*attached, astia::net::protocol_id::ipv4, target_span);

        pending.resume();
        assert(!pending.done());
        assert(discoverer.requests == 1);

        auto unbound = astia::net::bus::unbind(device);

        unbound.resume();
        assert(unbound.done());
        assert(unbound.error() == astia::error_t::enone);
        assert(device.attached() == nullptr);
        assert(astia::net::resolve_link(stale).get() == nullptr);
        assert(!old_lease);

        pending.resume();
        assert(pending.done());
        assert(pending.error() == astia::error_t::enodev);

        assert(!astia::net::select_route(remote));
        assert(!astia::net::lookup_route(
            astia::net::address_family::inet,
            astia::span<const astia::u8>(remote_bytes, sizeof remote_bytes)));
        assert(astia::net::route_count() == 0);

        auto rebound = astia::net::bus::bind(device);

        rebound.resume();
        assert(rebound.done());
        assert(rebound.value() != nullptr && *rebound.value());
        assert(device.attached() != nullptr);

        const astia::net::link_ref fresh = astia::net::link_ref::of(*device.attached());

        assert(fresh != stale);
        assert(astia::net::resolve_link(stale).get() == nullptr);
        assert(astia::net::resolve_link(fresh).get() == device.attached());
        assert(!old_lease);

        auto final_unbind = astia::net::bus::unbind(device);

        final_unbind.resume();
        assert(final_unbind.done());
        assert(final_unbind.error() == astia::error_t::enone);

        astia::net::unregister_discoverer(discoverer);
        assert(astia::di::current().resolve<astia::net::registry>()->unregister_device(
            device));

        astia::net::unregister_driver_now(driver);
    }

    {
        // A lease obtained while the link is live must not keep a pointer to
        // it: every access re-resolves, so using it after destruction is a
        // clean miss instead of a use-after-free.
        auto* transient = new fake_link;

        const astia::net::link_ref stale = astia::net::link_ref::of(*transient);

        assert(astia::net::resolve_link(stale).get() == transient);

        const astia::net::link_lease lease = astia::net::resolve_link(stale);

        assert(lease);
        assert(lease->identity() == stale.identity);

        delete transient;

        assert(!lease);
        assert(lease.get() == nullptr);
        assert(astia::net::resolve_link(stale).get() == nullptr);
    }
}
