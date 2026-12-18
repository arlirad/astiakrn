#include <astia/hw/pci.hpp>
#include <astia/io.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/module.hpp>

#include <cassert>

namespace {
    unsigned    dma_release_count = 0;
    const void* released_dma[16]{};
    unsigned    released_dma_count = 0;
    unsigned    event_sequence     = 0;
    unsigned    dma_release_sequence[16]{};
    unsigned    bus_master_disable_sequence = 0;
    unsigned    bus_master_disables         = 0;
    bool        disable_result              = true;
    bool (*before_disable_check)()          = nullptr;

    void reset_release_tracking() {
        released_dma_count = 0;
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

namespace astia::hw {
    bool pci_enable_bus_master(pci_device& device) {
        device.command |= 1u << 2;
        device.bus_master_enabled = true;

        return true;
    }

    bool pci_map_bar(pci_device& device, u8 index) {
        if (device.bars[index].mapped_valid)
            return false;

        device.bars[index].mapped_valid = true;

        return true;
    }

    bool pci_unmap_bar(pci_device& device, u8 index) {
        if (!device.bars[index].mapped_valid)
            return false;

        device.bars[index].mapped_valid = false;

        return true;
    }

    bool pci_disable_bus_master(pci_device& device) {
        ++bus_master_disables;

        if (before_disable_check != nullptr && !before_disable_check())
            return false;

        if (!disable_result)
            return false;

        device.command &= ~(1u << 2);
        device.bus_master_enabled = false;

        bus_master_disable_sequence = ++event_sequence;

        return true;
    }
} // namespace astia::hw

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, u32) {}

    void emit(level, const char*, u32) {}
} // namespace astia::log::detail

#define ASTIA_TEARDOWN_TEST 1
#include "../virtio_blk.cpp"
}

namespace {
    controller*             observed_controller = nullptr;
    volatile unsigned char* observed_registers  = nullptr;

    bool virtio_stopped() {
        return observed_controller != nullptr && observed_registers != nullptr &&
               !observed_controller->_requestqueue.enabled &&
               observed_registers[0x14] == 0;
    }
}

int main() {
    reset_release_tracking();

    controller            value{};
    astia::core::clsource request_source;
    astia::io::request    request(request_source, nullptr, 512, 0, 0,
                                  astia::io::direction::input);

    value.pending.active = true;
    value.pending.io     = &request;

    assert(request.cancel_device(true));
    value.quiesce();

    const unsigned before_release = dma_release_count;

    value.release();
    assert(dma_release_count == before_release);

    long result = 0;

    assert(value.complete_async(request, result));
    assert(result == -19);
    assert(!value.complete_async(request, result));

    value.release();
    assert(dma_release_count == before_release + 3);

    {
        reset_release_tracking();

        controller                               unsafe{};
        alignas(uint32_t) volatile unsigned char registers[0x40]{};

        unsafe.common                = mmio{registers};
        unsafe.ring_reset            = true;
        unsafe._requestqueue.enabled = true;
        registers[0x38]              = 1;
        unsafe.pending.active        = true;
        unsafe.pending.io            = nullptr;

        const unsigned before_unsafe = dma_release_count;

        unsafe.quiesce();
        unsafe.release();
        assert(dma_release_count == before_unsafe);
    }

    {
        reset_release_tracking();

        controller                               ordered{};
        astia::hw::pci_device                    pci{};
        alignas(uint32_t) volatile unsigned char registers[0x40]{};

        registers[0x14]               = 0xff;
        ordered.pci                   = &pci;
        ordered.common                = mmio{registers};
        ordered._requestqueue.enabled = true;
        ordered.dma_enabled           = true;
        ordered.started               = true;
        pci.command                   = 1u << 2;
        pci.bus_master_enabled        = true;

        observed_controller  = &ordered;
        observed_registers   = registers;
        before_disable_check = &virtio_stopped;

        const unsigned releases_before = dma_release_count;
        const unsigned disables_before = bus_master_disables;
        const unsigned sequence_before = event_sequence;

        ordered.stop();

        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(!ordered._requestqueue.enabled);
        assert(registers[0x14] == 0);
        assert(bus_master_disables == disables_before + 1);
        assert(bus_master_disable_sequence > sequence_before);
        assert(dma_release_count == releases_before + 1);
        assert(dma_release_sequence[released_dma_count - 1] >
               bus_master_disable_sequence);

        const unsigned releases_first = dma_release_count;
        const unsigned disables_first = bus_master_disables;

        ordered.stop();
        assert(dma_release_count == releases_first);
        assert(bus_master_disables == disables_first);
        assert(!pci.bus_master_enabled);

        before_disable_check = nullptr;
        observed_controller  = nullptr;
        observed_registers   = nullptr;
    }

    {
        reset_release_tracking();

        controller            failed{};
        astia::hw::pci_device pci{};

        failed.pci             = &pci;
        failed.dma_enabled     = true;
        failed.quiescing       = true;
        failed.quiesce_safe    = true;
        failed.started         = true;
        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;
        disable_result         = false;

        const unsigned releases_before = dma_release_count;
        const unsigned disables_before = bus_master_disables;

        failed.release();

        assert(bus_master_disables == disables_before + 1);
        assert(failed.release_pending);
        assert(dma_release_count == releases_before);
        assert(pci.bus_master_enabled);

        disable_result = true;
    }

    {
        reset_release_tracking();

        controller            stopped{};
        astia::hw::pci_device pci{};

        stopped.pci            = &pci;
        stopped.dma_enabled    = true;
        stopped.quiescing      = true;
        stopped.quiesce_safe   = false;
        stopped.started        = true;
        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;

        const unsigned releases_before = dma_release_count;

        stopped.release();

        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(stopped.release_pending);
        assert(dma_release_count == releases_before);
    }
}

namespace astia::arch {
    void cpu::relax() noexcept {}

    void cpu::full_fence() noexcept {}
} // namespace astia::arch
