#include "nvme_test_support.hpp"

#define ASTIA_TEARDOWN_TEST 1
#include <astia/hw/pci.hpp>

#include "../nvme.cpp"
}

namespace {
    controller*             observed_controller = nullptr;
    volatile unsigned char* observed_registers  = nullptr;

    bool nvme_stopped() {
        return observed_controller != nullptr && observed_registers != nullptr &&
               observed_registers[0x14] == 0;
    }

    bool nvme_stopped_without_release() {
        return nvme_stopped() && nvme_test::released_dma_count == 0;
    }
}

int main() {
    nvme_test::reset_release_tracking();

    controller            value{};
    astia::core::clsource request_source;
    astia::io::request    request(request_source, nullptr, 512, 0, 0,
                                  astia::io::direction::input);

    auto& pending = value.async_requests[0];

    pending.used    = true;
    pending.request = &request;

    assert(request.cancel_device(true));
    value.quiesce();

    const unsigned before_release = nvme_test::dma_release_count;

    value.release();
    assert(nvme_test::dma_release_count == before_release);

    long result = 0;

    assert(value.complete_async(request, result));
    assert(result == -19);
    assert(!value.complete_async(request, result));

    value.release();
    assert(nvme_test::dma_release_count == before_release + 7);

    {
        nvme_test::reset_release_tracking();

        controller                               unsafe{};
        alignas(unsigned) volatile unsigned char registers[0x20]{};

        registers[0x14]                  = 1;
        registers[0x1c]                  = 2;
        unsafe.registers                 = registers;
        unsafe.started                   = true;
        unsafe.async_requests[0].used    = true;
        unsafe.async_requests[0].request = nullptr;

        const unsigned before_unsafe = nvme_test::dma_release_count;

        unsafe.quiesce();
        unsafe.release();
        assert(nvme_test::dma_release_count == before_unsafe);
    }

    {
        nvme_test::reset_release_tracking();

        controller                               ordered{};
        astia::hw::pci_device                    pci{};
        alignas(unsigned) volatile unsigned char registers[0x20]{};

        registers[0x14]        = 1;
        ordered.pci            = &pci;
        ordered.registers      = registers;
        ordered.started        = true;
        ordered.dma_enabled    = true;
        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;

        observed_controller             = &ordered;
        observed_registers              = registers;
        nvme_test::before_disable_check = &nvme_stopped;

        const unsigned releases_before = nvme_test::dma_release_count;
        const unsigned release_index   = nvme_test::released_dma_count;
        const unsigned disables_before = nvme_test::bus_master_disables;
        const unsigned sequence_before = nvme_test::event_sequence;

        ordered.stop();

        assert(registers[0x14] == 0);
        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(nvme_test::bus_master_disables == disables_before + 1);
        assert(nvme_test::bus_master_disable_sequence > sequence_before);
        assert(nvme_test::dma_release_count > releases_before);

        for (unsigned i = release_index; i < nvme_test::released_dma_count; ++i) {
            assert(nvme_test::dma_release_sequence[i] >
                   nvme_test::bus_master_disable_sequence);
        }

        const unsigned releases_first = nvme_test::dma_release_count;
        const unsigned disables_first = nvme_test::bus_master_disables;

        ordered.stop();
        assert(nvme_test::dma_release_count == releases_first);
        assert(nvme_test::bus_master_disables == disables_first);
        assert(!pci.bus_master_enabled);

        nvme_test::before_disable_check = nullptr;
        observed_controller             = nullptr;
        observed_registers              = nullptr;
    }

    {
        nvme_test::reset_release_tracking();

        controller            failed{};
        astia::hw::pci_device pci{};

        failed.pci                           = &pci;
        failed.dma_enabled                   = true;
        failed.quiescing                     = true;
        failed.quiesce_safe                  = true;
        failed.started                       = true;
        pci.command                          = 1u << 2;
        pci.bus_master_enabled               = true;
        nvme_test::disable_bus_master_result = false;

        const unsigned releases_before = nvme_test::dma_release_count;
        const unsigned disables_before = nvme_test::bus_master_disables;

        failed.release();

        assert(nvme_test::bus_master_disables == disables_before + 1);
        assert(failed.release_pending);
        assert(nvme_test::dma_release_count == releases_before);
        assert(pci.bus_master_enabled);

        nvme_test::disable_bus_master_result = true;
    }

    {
        nvme_test::reset_release_tracking();

        controller            stopped{};
        astia::hw::pci_device pci{};

        stopped.pci            = &pci;
        stopped.dma_enabled    = true;
        stopped.quiescing      = true;
        stopped.quiesce_safe   = false;
        stopped.started        = true;
        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;

        const unsigned releases_before = nvme_test::dma_release_count;

        stopped.release();

        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(stopped.release_pending);
        assert(nvme_test::dma_release_count == releases_before);
    }

    {
        nvme_test::reset_release_tracking();

        controller                               quarantined{};
        astia::hw::pci_device                    pci{};
        alignas(unsigned) volatile unsigned char registers[0x20]{};

        nvme_test::host_dma = true;
        registers[0x14]     = 1;
        registers[0x1c]     = 0;

        quarantined.pci         = &pci;
        quarantined.registers   = registers;
        quarantined.started     = true;
        quarantined.dma_enabled = true;

        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;

        auto& stalled = quarantined.async_requests[0];

        stalled.used          = true;
        stalled.completed     = true;
        stalled.quarantined   = true;
        stalled.hardware_done = false;
        stalled.request       = nullptr;

        assert(stalled.bounce.allocate());

        observed_controller             = &quarantined;
        observed_registers              = registers;
        nvme_test::before_disable_check = &nvme_stopped_without_release;

        const unsigned release_index = nvme_test::released_dma_count;

        quarantined.stop();

        assert(registers[0x14] == 0);
        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(!stalled.used);
        assert(nvme_test::released_dma_count > release_index);
        assert(nvme_test::dma_release_sequence[release_index] >
               nvme_test::bus_master_disable_sequence);

        nvme_test::host_dma             = false;
        nvme_test::before_disable_check = nullptr;
        observed_controller             = nullptr;
        observed_registers              = nullptr;
    }

    return 0;
}
