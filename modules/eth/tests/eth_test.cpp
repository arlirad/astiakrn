#include <astia/mm/dma_buffer.hpp>
#include <astia/net/link.hpp>
#include <astia/net/netdev.hpp>
#include <astia/net/protocol.hpp>

#include "../link/driver.hpp"

#include <atomic>
#include <barrier>
#include <cassert>
#include <chrono>
#include <functional>
#include <thread>

namespace astia::mm {
    namespace {
        u8  dma_storage[4096]{};
        u32 dma_release_count = 0;
    }

    dma_buffer::dma_buffer(dma_buffer&& other) noexcept {
        swap(other);
    }

    dma_buffer& dma_buffer::operator=(dma_buffer&& other) noexcept {
        if (this != &other) {
            release();
            swap(other);
        }

        return *this;
    }

    dma_buffer::~dma_buffer() {
        release();
    }

    bool dma_buffer::allocate(usz pages, bool, u64) {
        release();

        if (pages == 0)
            return false;

        _physical = 1;
        _address  = dma_storage;
        _pages    = pages;

        return true;
    }

    void dma_buffer::release() {
        if (_address != nullptr)
            ++dma_release_count;

        _physical = 0;
        _address  = nullptr;
        _pages    = 0;
    }

    void dma_buffer::abandon() {
        release();
    }

    void dma_buffer::swap(dma_buffer& other) noexcept {
        const u64 physical = _physical;

        _physical       = other._physical;
        other._physical = physical;

        void* address = _address;

        _address       = other._address;
        other._address = address;

        const usz pages = _pages;

        _pages       = other._pages;
        other._pages = pages;
    }
} // namespace astia::mm

namespace astia::net {
    void rx(protocol_id, const protocol_packet&) {}

    void rx(protocol_id, link&, const address&, packet_view) {}
} // namespace astia::net

namespace astia::core {
    bool schedule_resume(std::coroutine_handle<>, astia::u64) {
        return false;
    }

    void cancel_resume(std::coroutine_handle<>, astia::u64) {}
} // namespace astia::core

namespace {
    using astia::u32;
    using astia::u8;

    constexpr u8 mac_a[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x0a};
    constexpr u8 mac_b[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x0b};

    astia::net::netdev& make_device(astia::net::netdev& device, const u8* mac) {
        device.set_kind(astia::net::link_kind::ethernet);
        device.set_mac(mac);

        return device;
    }

    astia::mm::shptr<astia::net::link> create(astia::eth::driver& driver,
                                              astia::net::netdev& device) {
        auto reference = astia::mm::shptr<astia::net::netdev>::borrowed(&device);
        auto task      = driver.create(device, reference);

        while (!task.done()) {
            task.resume();
        }

        assert(!task.failed());
        assert(task.value() != nullptr);

        return *task.value();
    }

    struct create_outcome {
        astia::mm::shptr<astia::net::link> link{};
    };

    void run_create(astia::eth::driver& driver, astia::net::netdev& device,
                    std::barrier<>& gate, create_outcome& outcome) {
        auto reference = astia::mm::shptr<astia::net::netdev>::borrowed(&device);
        auto task      = driver.create(device, reference);

        gate.arrive_and_wait();

        while (!task.done()) {
            task.resume();
        }

        assert(!task.failed());
        assert(task.value() != nullptr);

        outcome.link = *task.value();
    }

    void test_single_attach() {
        astia::eth::driver driver;
        astia::net::netdev device("eth0");

        make_device(device, mac_a);

        auto link = create(driver, device);

        assert(link);
        assert(link->kind() == astia::net::link_kind::ethernet);
        assert(link->local_address() == device.address());

        driver.destroy_now(*link.get());

        assert(!link->local_address().valid());
    }

    void test_concurrent_same_link() {
        for (u32 round = 0; round < 64; ++round) {
            astia::eth::link   link;
            astia::net::netdev devices[2] = {astia::net::netdev{"eth0"},
                                             astia::net::netdev{"eth1"}};

            make_device(devices[0], mac_a);
            make_device(devices[1], mac_b);

            std::barrier gate{3};

            std::atomic<u32> wins{0};
            std::atomic<u32> losses{0};
            std::atomic<u32> winner{2};

            auto attach = [&](u32 index) {
                gate.arrive_and_wait();

                if (link.attach(devices[index],
                                astia::mm::shptr<astia::net::netdev>::borrowed(
                                    &devices[index]))) {
                    winner.store(index, std::memory_order_relaxed);
                    wins.fetch_add(1, std::memory_order_relaxed);
                }
                else {
                    losses.fetch_add(1, std::memory_order_relaxed);
                }
            };

            std::thread first(attach, 0);
            std::thread second(attach, 1);

            gate.arrive_and_wait();

            first.join();
            second.join();

            assert(wins.load(std::memory_order_relaxed) == 1);
            assert(losses.load(std::memory_order_relaxed) == 1);

            const u32 won = winner.load(std::memory_order_relaxed);

            assert(won < 2);
            assert(link.local_address() == devices[won].address());

            link.detach();

            const u32 lost = 1 - won;

            assert(!link.local_address().valid());
            assert(link.attach(
                devices[lost],
                astia::mm::shptr<astia::net::netdev>::borrowed(&devices[lost])));

            link.detach();
        }
    }

    void test_concurrent_slot_claim() {
        astia::eth::driver driver;

        astia::net::netdev fillers[3]    = {astia::net::netdev{"fill0"},
                                            astia::net::netdev{"fill1"},
                                            astia::net::netdev{"fill2"}};
        astia::net::netdev contenders[2] = {astia::net::netdev{"race0"},
                                            astia::net::netdev{"race1"}};

        for (auto& filler : fillers) {
            make_device(filler, mac_a);

            auto link = create(driver, filler);

            assert(link);
        }

        make_device(contenders[0], mac_a);
        make_device(contenders[1], mac_b);

        for (u32 round = 0; round < 32; ++round) {
            std::barrier gate{3};

            create_outcome outcomes[2];

            std::thread first(run_create, std::ref(driver), std::ref(contenders[0]),
                              std::ref(gate), std::ref(outcomes[0]));
            std::thread second(run_create, std::ref(driver), std::ref(contenders[1]),
                               std::ref(gate), std::ref(outcomes[1]));

            gate.arrive_and_wait();

            first.join();
            second.join();

            const bool first_won  = static_cast<bool>(outcomes[0].link);
            const bool second_won = static_cast<bool>(outcomes[1].link);

            assert(first_won != second_won);

            const u32 won  = first_won ? 0 : 1;
            const u32 lost = 1 - won;

            assert(outcomes[won].link->local_address() == contenders[won].address());

            driver.destroy_now(*outcomes[won].link.get());

            auto retried = create(driver, contenders[lost]);

            assert(retried);
            assert(retried->local_address() == contenders[lost].address());

            driver.destroy_now(*retried.get());
        }
    }

    void test_reused_slot_generations() {
        astia::eth::driver driver;
        astia::net::netdev first_device("eth0");
        astia::net::netdev second_device("eth1");

        make_device(first_device, mac_a);
        make_device(second_device, mac_b);

        auto first = create(driver, first_device);

        assert(first);
        assert(first->reidentify());

        const astia::net::link_ref stale = astia::net::link_ref::of(*first.get());

        assert(stale);
        assert(astia::net::resolve_link(stale));

        driver.destroy_now(*first.get());

        assert(first->identity() == astia::net::no_link_identity);
        assert(!astia::net::resolve_link(stale));

        auto second = create(driver, second_device);

        assert(second);
        assert(second.get() == first.get());
        assert(second->reidentify());

        const astia::net::link_ref fresh = astia::net::link_ref::of(*second.get());

        assert(fresh);
        assert(fresh.identity != stale.identity);
        assert(!astia::net::resolve_link(stale));
        assert(astia::net::resolve_link(fresh).get() == second.get());
        assert(second->local_address() == second_device.address());

        driver.destroy_now(*second.get());

        assert(!astia::net::resolve_link(fresh));
    }

    void test_detach_waits_for_inflight_send() {
        astia::eth::driver driver;
        astia::net::netdev device("eth0");

        make_device(device, mac_a);
        device.add_link_flags(astia::net::link_up);

        // The link keeps only a weak reference, so the strong one must stay
        // alive for the whole send.
        auto reference = astia::mm::shptr<astia::net::netdev>::borrowed(&device);
        auto created   = driver.create(device, reference);

        while (!created.done()) {
            created.resume();
        }

        assert(!created.failed());
        assert(created.value() != nullptr);

        auto link = *created.value();

        struct send_window {
            std::atomic<bool> entered{false};
            std::atomic<bool> detach_started{false};
            std::atomic<bool> detach_done{false};
            std::atomic<bool> released{false};
        } window;

        astia::eth::test_hooks::slot_acquired_context = &window;
        astia::eth::test_hooks::slot_acquired         = [](void* context) {
            auto& state = *static_cast<send_window*>(context);

            const u32 before = astia::mm::dma_release_count;

            state.entered.store(true);

            while (!state.detach_started.load()) {
                std::this_thread::yield();
            }

            // detach() may finish only after this send leaves the critical
            // section.  Give it every chance to run: if it released the slot
            // buffers now, we would fill freed DMA memory.
            for (u32 spin = 0; spin < 200 && !state.detach_done.load(); ++spin) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }

            if (astia::mm::dma_release_count != before)
                state.released.store(true);
        };

        std::thread detached([&] {
            while (!window.entered.load()) {
                std::this_thread::yield();
            }

            window.detach_started.store(true);

            static_cast<astia::eth::link&>(*link).detach();

            window.detach_done.store(true);
        });

        const u8 payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};

        // A named address: send() is a coroutine and must not read a
        // temporary of the caller's full expression after resuming.
        const astia::net::address destination =
            astia::net::address::from_packet(mac_b, 6);

        auto task = link->send(destination, astia::net::protocol_id::ipv4,
                               astia::span<const u8>(payload, sizeof payload), {});

        while (!task.done()) {
            task.resume();
        }

        detached.join();

        assert(!window.released.load());
        assert(window.detach_done.load());

        astia::eth::test_hooks::slot_acquired         = nullptr;
        astia::eth::test_hooks::slot_acquired_context = nullptr;

        assert(!link->local_address().valid());
    }

    void test_detach_reset_reenters_send() {
        astia::eth::driver driver;
        astia::net::netdev device("eth0");

        make_device(device, mac_a);
        device.add_link_flags(astia::net::link_up);

        auto reference = astia::mm::shptr<astia::net::netdev>::borrowed(&device);
        auto created   = driver.create(device, reference);

        while (!created.done()) {
            created.resume();
        }

        assert(!created.failed());
        assert(created.value() != nullptr);

        auto link = *created.value();

        struct quiesce_probe {
            astia::net::link*   link = nullptr;
            astia::net::address destination{};
            u8                  payload[1]      = {1};
            astia::error_t      result          = astia::error_t::enone;
            bool                reentered       = false;
            u32                 releases_before = 0;
        } probe;

        probe.link        = link.get();
        probe.destination = astia::net::address::from_packet(mac_b, 6);

        device.tx().set_quiesce(
            [](void* context) {
                auto& state = *static_cast<quiesce_probe*>(context);

                auto task = state.link->send(
                    state.destination, astia::net::protocol_id::ipv4,
                    astia::span<const u8>(state.payload, sizeof state.payload), {});

                while (!task.done()) {
                    task.resume();
                }

                state.result    = task.error();
                state.reentered = true;

                state.releases_before = astia::mm::dma_release_count;
            },
            &probe);

        const u32 releases_at_attach = astia::mm::dma_release_count;

        auto queued =
            link->send(probe.destination, astia::net::protocol_id::ipv4,
                       astia::span<const u8>(probe.payload, sizeof probe.payload), {});

        while (!queued.done()) {
            queued.resume();
        }

        assert(queued.error() == astia::error_t::enone);

        static_cast<astia::eth::link&>(*link).detach();

        device.tx().set_quiesce(nullptr, nullptr);

        assert(probe.reentered);
        assert(probe.result == astia::error_t::enodev);
        assert(probe.releases_before == releases_at_attach);
        assert(astia::mm::dma_release_count == releases_at_attach + 4);
        assert(!link->local_address().valid());
    }
} // namespace

int main() {
    // IPv4 multicast maps to 01:00:5e and the low 23 bits of the group.
    {
        const astia::eth::mac group = astia::eth::mac::multicast(0xef010203u);

        assert(group.bytes[0] == 0x01 && group.bytes[1] == 0x00 &&
               group.bytes[2] == 0x5e);
        assert(group.bytes[3] == 0x01 && group.bytes[4] == 0x02 &&
               group.bytes[5] == 0x03);
        assert(group.multicast());
    }

    test_single_attach();
    test_concurrent_same_link();
    test_concurrent_slot_claim();
    test_reused_slot_generations();
    test_detach_waits_for_inflight_send();
    test_detach_reset_reenters_send();

    return 0;
}
