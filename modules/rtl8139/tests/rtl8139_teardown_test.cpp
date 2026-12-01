#include <astia/mm/dma_buffer.hpp>
#include <astia/module.hpp>

#include "../rtl8139_protocol.hpp"

#include <cassert>

namespace {
    unsigned                dma_release_count = 0;
    const void*             released_dma[16]{};
    unsigned                released_dma_count = 0;
    unsigned                event_sequence     = 0;
    unsigned                dma_release_sequence[16]{};
    unsigned                bus_master_disable_sequence = 0;
    bool                    unregister_result           = true;
    bool                    stopped_at_disable          = false;
    volatile unsigned char* observed_registers          = nullptr;

    void reset_release_tracking() {
        released_dma_count = 0;
    }

    bool rtl_stopped() {
        return observed_registers != nullptr &&
               (observed_registers[0x37] &
                (astia::rtl8139::command_receiver_enable |
                 astia::rtl8139::command_transmitter_enable)) == 0;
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

        dma_release_sequence[released_dma_count] = ++event_sequence;
        released_dma[released_dma_count++]       = this;

        ++dma_release_count;
    }

    void dma_buffer::swap(dma_buffer&) noexcept {}
}

namespace astia::arch {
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

namespace astia::core::detail {
    bool disarm_timer(void*) {
        return true;
    }

    bool arm_timer_callback(void*, void (*)(void*), u64) {
        return false;
    }
}

namespace astia::module {
    msix_route::~msix_route() {}

    msix_route& msix_route::operator=(msix_route&&) noexcept {
        return *this;
    }

    bool pci_enable_bus_master(hw::pci_device& device) {
        device.command |= 1u << 2;
        device.bus_master_enabled = true;

        return true;
    }

    bool pci_disable_bus_master(hw::pci_device& device) {
        stopped_at_disable = rtl_stopped();

        device.command &= ~(1u << 2);
        device.bus_master_enabled = false;

        bus_master_disable_sequence = ++event_sequence;

        return true;
    }

    bool pci_unmap_bar(hw::pci_device& device, u8 index) {
        if (!device.bars[index].mapped_valid)
            return false;

        device.bars[index].mapped_valid = false;

        return true;
    }

    bool pci_msix_disable(msix_route*) {
        return true;
    }

    bool pci_msix_release(msix_route*) {
        return true;
    }

    void log(const char*, const char*) {}

    void log_u64(const char*, const char*, u64) {}
} // namespace astia::module

#define ASTIA_RTL8139_TEARDOWN_TEST 1
#include "../rtl8139.cpp"

namespace {
    struct rtl8139_test_access {
        static void configure(rtl8139_controller& value, astia::hw::pci_device& pci,
                              volatile unsigned char* registers) {
            value._pci        = &pci;
            value._bus_master = true;
            value._registers  = astia::rtl8139::register_file(registers, 0x100);
            value._state      = astia::rtl8139::device_state::probed_no_irq;
        }

        static void claim_intx(rtl8139_controller& value) {
            assert(value._intx.claim(7));
        }

        static astia::rtl8139::device_state state(const rtl8139_controller& value) {
            return value._state;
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
        const unsigned sequence_before = event_sequence;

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
        const unsigned sequence_first = event_sequence;

        assert(value.detach_process() == 0);
        assert(dma_release_count == releases_first);
        assert(event_sequence == sequence_first);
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

    return 0;
}
