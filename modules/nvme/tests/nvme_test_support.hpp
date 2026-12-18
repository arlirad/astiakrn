#pragma once

#include <astia/arch/cpu.hpp>
#include <astia/dev/pci_irq.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/module.hpp>

#include <cassert>
#include <cstdlib>

namespace astia::arch {
    void cpu::relax() noexcept {}

    void cpu::full_fence() noexcept {}
} // namespace astia::arch

namespace nvme_test {
    inline unsigned    dma_release_count = 0;
    inline const void* released_dma[256]{};
    inline unsigned    released_dma_count        = 0;
    inline bool        host_dma                  = false;
    inline astia::u64  bar_mapped                = 0;
    inline astia::u64  bar_size                  = 0x4000;
    inline unsigned    bus_master_enables        = 0;
    inline unsigned    bus_master_disables       = 0;
    inline unsigned    bar_maps                  = 0;
    inline unsigned    bar_unmaps                = 0;
    inline unsigned    msix_disables             = 0;
    inline bool        map_bar_result            = true;
    inline bool        unmap_bar_result          = true;
    inline bool        disable_msix_result       = true;
    inline bool        disable_bus_master_result = true;
    inline bool (*before_disable_check)()        = nullptr;
    inline unsigned event_sequence               = 0;
    inline unsigned dma_release_sequence[256]{};
    inline unsigned bus_master_disable_sequence = 0;

    inline void reset_release_tracking() {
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

    bool dma_buffer::allocate(usz pages, bool zero, u64) {
        if (!nvme_test::host_dma || pages == 0)
            return false;

        const usz size = pages * astia::mm::page_size;

        auto* memory =
            static_cast<unsigned char*>(std::aligned_alloc(astia::mm::page_size, size));
        if (memory == nullptr)
            return false;

        if (zero) {
            for (usz i = 0; i < size; ++i) {
                memory[i] = 0;
            }
        }

        _physical = reinterpret_cast<astia::u64>(memory);
        _address  = memory;
        _pages    = pages;

        return true;
    }

    void dma_buffer::release() {
        if (_address != nullptr) {
            std::free(_address);

            _physical = 0;
            _address  = nullptr;
            _pages    = 0;
        }

        for (unsigned i = 0; i < nvme_test::released_dma_count; ++i) {
            if (nvme_test::released_dma[i] == this)
                return;
        }

        assert(nvme_test::released_dma_count <
               sizeof nvme_test::released_dma / sizeof nvme_test::released_dma[0]);

        nvme_test::dma_release_sequence[nvme_test::released_dma_count] =
            ++nvme_test::event_sequence;
        nvme_test::released_dma[nvme_test::released_dma_count++] = this;

        ++nvme_test::dma_release_count;
    }

    void dma_buffer::swap(dma_buffer&) noexcept {}
}

namespace astia::hw {
    pci_msix_route::~pci_msix_route() {}

    bool pci_enable_bus_master(pci_device& device) {
        device.command |= 1u << 2;
        device.bus_master_enabled = true;

        ++nvme_test::bus_master_enables;

        return true;
    }

    bool pci_disable_bus_master(pci_device& device) {
        ++nvme_test::bus_master_disables;

        if (nvme_test::before_disable_check != nullptr &&
            !nvme_test::before_disable_check())
            return false;

        if (!nvme_test::disable_bus_master_result)
            return false;

        device.command &= ~(1u << 2);
        device.bus_master_enabled = false;

        nvme_test::bus_master_disable_sequence = ++nvme_test::event_sequence;

        return true;
    }

    bool pci_disable_msix(pci_device&) {
        ++nvme_test::msix_disables;

        return nvme_test::disable_msix_result;
    }

    bool pci_map_bar(pci_device& device, u8 index) {
        if (!nvme_test::map_bar_result || device.bars[index].mapped_valid)
            return false;

        device.bars[index].mapped_valid = true;

        ++nvme_test::bar_maps;

        return true;
    }

    bool pci_unmap_bar(pci_device& device, u8 index) {
        if (!device.bars[index].mapped_valid)
            return false;

        ++nvme_test::bar_unmaps;

        if (!nvme_test::unmap_bar_result)
            return false;

        device.bars[index].mapped_valid = false;

        return true;
    }

    u64 pci_bar_mapped(const pci_device&, u8) {
        return nvme_test::bar_mapped;
    }

    u64 pci_bar_size(const pci_device&, u8) {
        return nvme_test::bar_size;
    }

    bool pci_msix_request(pci_device*, arch::interrupt_vector_handler, void*,
                          pci_msix_route*) {
        return false;
    }

    bool pci_msix_program(pci_msix_route*) {
        return false;
    }

    bool pci_msix_enable(pci_msix_route*) {
        return false;
    }

    bool pci_msix_unmask(pci_msix_route*) {
        return true;
    }

    bool pci_msix_disable(pci_msix_route*) {
        return true;
    }

    bool pci_msix_release(pci_msix_route*) {
        return true;
    }
}

namespace astia::dev {
    // Host tests never route a real PCI interrupt: the controller sees no
    // source and stays on its direct/polling path.
    irq* pci_irq_for(astia::hw::pci_device&) {
        return nullptr;
    }
} // namespace astia::dev

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, u32) {}

    void emit(level, const char*, u32) {}
} // namespace astia::log::detail
