#include <astia/core/timer.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/net/netdev.hpp>

#include "../rtl8139_protocol.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <thread>

namespace {
    unsigned                dma_release_count = 0;
    const void*             released_dma[16]{};
    unsigned                released_dma_count = 0;
    std::atomic<unsigned>   event_sequence{0};
    unsigned                dma_release_sequence[16]{};
    unsigned                bus_master_disable_sequence = 0;
    bool                    unregister_result           = true;
    bool                    stopped_at_disable          = false;
    volatile unsigned char* observed_registers          = nullptr;
    astia::u64              timer_now                   = 0;

    std::atomic<bool>     poll_hook_entered{false};
    std::atomic<bool>     detach_started{false};
    std::atomic<bool>     detach_done{false};
    std::atomic<unsigned> callback_marker{0};
    std::atomic<unsigned> counting_poll_calls{0};
    int                   detach_status = 0;

    void reset_release_tracking() {
        released_dma_count = 0;
    }

    bool rtl_stopped() {
        return observed_registers != nullptr &&
               (observed_registers[0x37] &
                (astia::rtl8139::command_receiver_enable |
                 astia::rtl8139::command_transmitter_enable)) == 0;
    }

    void counting_poll_hook() {
        counting_poll_calls.fetch_add(1, std::memory_order_relaxed);
    }

    void blocking_poll_hook() {
        poll_hook_entered.store(true, std::memory_order_release);

        while (!detach_started.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        // A teardown that only disarms the timer completes here while the
        // callback is still running.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        assert(!detach_done.load(std::memory_order_acquire));

        // Recorded before service_polled(); detach's DMA release must be
        // ordered after it.
        callback_marker.store(event_sequence.fetch_add(1) + 1, std::memory_order_release);
    }

    void advance_timer(astia::u64 ticks) {
        timer_now += ticks;

        astia::core::run_timers(timer_now * 1000000ull);
    }
}

namespace astia::mm {
    dma_buffer::dma_buffer(dma_buffer&&) noexcept {}

    dma_buffer& dma_buffer::operator=(dma_buffer&&) noexcept {
        return *this;
    }

    dma_buffer::~dma_buffer() {
        release();
    }

    bool dma_buffer::allocate(usz, bool, u64) {
        return false;
    }

    void dma_buffer::abandon() {
        assert(released_dma_count < sizeof released_dma / sizeof released_dma[0]);

        released_dma[released_dma_count++] = this;
    }

    void dma_buffer::release() {
        for (unsigned i = 0; i < released_dma_count; ++i) {
            if (released_dma[i] == this)
                return;
        }

        assert(released_dma_count < sizeof released_dma / sizeof released_dma[0]);

        dma_release_sequence[released_dma_count] = event_sequence.fetch_add(1) + 1;
        released_dma[released_dma_count++]       = this;

        ++dma_release_count;
    }

    void dma_buffer::swap(dma_buffer&) noexcept {}
}

namespace astia::arch {
    u64 timer_ticks() {
        return timer_now;
    }

    u32 timer_hz() {
        return 1000;
    }

    u64 timer_ns() {
        return timer_now * 1000000ull;
    }

    void arm_next_event(u64) {}

    bool unregister_irq_handler(u8) {
        return unregister_result;
    }

    bool mask_irq_handler(u8) {
        return true;
    }

    void cpu::nointerrupts() {}

    void cpu::interrupts() {}

    void cpu::relax() noexcept {}

    bool cpu::check_interrupts() {
        return false;
    }
}

namespace astia::hw {
    pci_msix_route::~pci_msix_route() {}

    pci_msix_route& pci_msix_route::operator=(pci_msix_route&&) noexcept {
        return *this;
    }

    bool pci_enable_bus_master(pci_device& device) {
        device.command |= 1u << 2;
        device.bus_master_enabled = true;

        return true;
    }

    bool pci_disable_bus_master(pci_device& device) {
        stopped_at_disable = rtl_stopped();

        device.command &= ~(1u << 2);
        device.bus_master_enabled = false;

        bus_master_disable_sequence = event_sequence.fetch_add(1) + 1;

        return true;
    }

    bool pci_unmap_bar(pci_device& device, u8 index) {
        if (!device.bars[index].mapped_valid)
            return false;

        device.bars[index].mapped_valid = false;

        return true;
    }

    bool pci_msix_disable(pci_msix_route*) {
        return true;
    }

    bool pci_msix_release(pci_msix_route*) {
        return true;
    }
} // namespace astia::hw

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, u32) {}

    void emit(level, const char*, u32) {}
} // namespace astia::log::detail

namespace astia::net {
    void netdev::dispatch_rx(packet_view) {}
} // namespace astia::net

#define ASTIA_RTL8139_TEARDOWN_TEST 1
#include "../rtl8139.cpp"

namespace {
    struct rtl8139_test_access {
        static void configure(rtl8139_controller& value, astia::hw::pci_device& pci,
                              volatile unsigned char* registers) {
            value._pci        = &pci;
            value._bus_master = true;
            value._registers  = astia::rtl8139::register_file(registers, 0x100);

            value.set_state(astia::rtl8139::device_state::probed_no_irq);
        }

        static void claim_intx(rtl8139_controller& value) {
            assert(value._intx.claim(7));
        }

        static void start_polling(rtl8139_controller& value) {
            value.start_polling();
        }

        static void stop_polling(rtl8139_controller& value) {
            value.stop_polling();
        }

        static void set_poll_hook(void (*hook)()) {
            rtl8139_controller::_poll_hook = hook;
        }

        static astia::rtl8139::device_state state(const rtl8139_controller& value) {
            return value.state();
        }
    };
}

int main() {
    reset_release_tracking();

    {
        rtl8139_controller                       value{};
        astia::hw::pci_device                    pci{};
        alignas(unsigned) volatile unsigned char registers[0x100]{};

        registers[0x37] = astia::rtl8139::command_receiver_enable |
                          astia::rtl8139::command_transmitter_enable;
        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;

        rtl8139_test_access::configure(value, pci, registers);

        observed_registers = registers;

        const unsigned releases_before = dma_release_count;
        const unsigned sequence_before = event_sequence.load();

        assert(value.detach_process() == 0);
        assert(rtl8139_test_access::state(value) ==
               astia::rtl8139::device_state::detached);
        assert(stopped_at_disable);
        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(registers[0x37] == 0);
        assert(dma_release_count == releases_before + 1);
        assert(dma_release_sequence[released_dma_count - 1] >
               bus_master_disable_sequence);
        assert(bus_master_disable_sequence > sequence_before);

        const unsigned releases_first = dma_release_count;
        const unsigned sequence_first = event_sequence.load();

        assert(value.detach_process() == 0);
        assert(dma_release_count == releases_first);
        assert(event_sequence.load() == sequence_first);
    }

    {
        reset_release_tracking();

        rtl8139_controller                       value{};
        astia::hw::pci_device                    pci{};
        alignas(unsigned) volatile unsigned char registers[0x100]{};

        registers[0x37] = astia::rtl8139::command_receiver_enable |
                          astia::rtl8139::command_transmitter_enable;
        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;

        rtl8139_test_access::configure(value, pci, registers);
        rtl8139_test_access::claim_intx(value);

        observed_registers = registers;
        unregister_result  = false;

        const unsigned releases_before = dma_release_count;

        assert(value.detach_process() != 0);
        assert(rtl8139_test_access::state(value) ==
               astia::rtl8139::device_state::stopping);
        assert(stopped_at_disable);
        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(registers[0x37] == 0);
        assert(dma_release_count == releases_before);

        unregister_result = true;

        assert(value.detach_process() == 0);
        assert(rtl8139_test_access::state(value) ==
               astia::rtl8139::device_state::detached);
        assert(dma_release_count == releases_before + 1);
    }

    // Teardown with no callback running disarms the queued entry and never
    // invokes it afterwards.
    {
        reset_release_tracking();
        counting_poll_calls.store(0);
        callback_marker.store(0);

        rtl8139_controller                       value{};
        astia::hw::pci_device                    pci{};
        alignas(unsigned) volatile unsigned char registers[0x100]{};

        registers[0x37] = astia::rtl8139::command_receiver_enable |
                          astia::rtl8139::command_transmitter_enable;
        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;

        rtl8139_test_access::configure(value, pci, registers);
        rtl8139_test_access::set_poll_hook(&counting_poll_hook);
        rtl8139_test_access::start_polling(value);

        observed_registers = registers;

        const unsigned releases_before = dma_release_count;

        assert(value.detach_process() == 0);
        assert(dma_release_count == releases_before + 1);
        assert(counting_poll_calls.load() == 0);

        advance_timer(10000);

        assert(counting_poll_calls.load() == 0);
        assert(rtl8139_test_access::state(value) ==
               astia::rtl8139::device_state::detached);
    }

    // A callback that is already running keeps the controller alive until it
    // returns; detach cannot release the DMA buffer underneath it.
    {
        reset_release_tracking();
        poll_hook_entered.store(false);
        detach_started.store(false);
        detach_done.store(false);
        callback_marker.store(0);

        rtl8139_controller                       value{};
        astia::hw::pci_device                    pci{};
        alignas(unsigned) volatile unsigned char registers[0x100]{};

        registers[0x37] = astia::rtl8139::command_receiver_enable |
                          astia::rtl8139::command_transmitter_enable;
        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;

        rtl8139_test_access::configure(value, pci, registers);
        rtl8139_test_access::set_poll_hook(&blocking_poll_hook);
        rtl8139_test_access::start_polling(value);

        observed_registers = registers;

        const unsigned releases_before = dma_release_count;

        std::thread detacher([&value] {
            while (!poll_hook_entered.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }

            detach_started.store(true, std::memory_order_release);

            detach_status = value.detach_process();

            detach_done.store(true, std::memory_order_release);
        });

        advance_timer(1);

        detacher.join();

        assert(detach_status == 0);
        assert(detach_done.load());
        assert(dma_release_count == releases_before + 1);
        assert(callback_marker.load() != 0);
        assert(dma_release_sequence[released_dma_count - 1] > callback_marker.load());
        assert(rtl8139_test_access::state(value) ==
               astia::rtl8139::device_state::detached);

        alignas(unsigned) unsigned char snapshot[0x100]{};

        for (unsigned i = 0; i < sizeof snapshot; ++i) {
            snapshot[i] = registers[i];
        }

        rtl8139_test_access::set_poll_hook(&counting_poll_hook);

        const unsigned sequence_after = event_sequence.load();

        advance_timer(10000);

        for (unsigned i = 0; i < sizeof snapshot; ++i) {
            assert(registers[i] == snapshot[i]);
        }

        assert(event_sequence.load() == sequence_after);
        assert(dma_release_count == releases_before + 1);
    }

    // Cancel and re-init: a stopped timer does not consume the next arm.
    {
        reset_release_tracking();
        counting_poll_calls.store(0);

        rtl8139_controller                       value{};
        astia::hw::pci_device                    pci{};
        alignas(unsigned) volatile unsigned char registers[0x100]{};

        registers[0x37] = astia::rtl8139::command_receiver_enable |
                          astia::rtl8139::command_transmitter_enable;
        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;

        rtl8139_test_access::configure(value, pci, registers);
        rtl8139_test_access::set_poll_hook(&counting_poll_hook);

        observed_registers = registers;

        rtl8139_test_access::start_polling(value);
        rtl8139_test_access::stop_polling(value);
        rtl8139_test_access::start_polling(value);

        advance_timer(1);
        assert(counting_poll_calls.load() == 1);

        advance_timer(1);
        assert(counting_poll_calls.load() == 2);

        assert(value.detach_process() == 0);
    }

    return 0;
}
