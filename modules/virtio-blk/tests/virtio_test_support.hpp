#pragma once

#include <astia/arch/cpu.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/module.hpp>

#include <cassert>
#include <cstdlib>

namespace virtio_test {
    inline unsigned    dma_release_count = 0;
    inline const void* released_dma[64]{};
    inline unsigned    released_dma_count        = 0;
    inline bool        host_dma                  = false;
    inline astia::u64  bar_size                  = 0x1000;
    inline unsigned    bus_master_enables        = 0;
    inline unsigned    bus_master_disables       = 0;
    inline unsigned    bar_maps                  = 0;
    inline unsigned    bar_unmaps                = 0;
    inline unsigned    msix_disables             = 0;
    inline bool        map_bar_result            = true;
    inline bool        unmap_bar_result          = true;
    inline bool        disable_msix_result       = true;
    inline bool        disable_bus_master_result = true;

    inline astia::u8 config[256]{};
    alignas(8) inline astia::u8 bar_memory[0x1000]{};

    inline void reset_release_tracking() {
        released_dma_count = 0;
    }

    inline void put16(astia::u8* base, unsigned offset, unsigned value) {
        base[offset]     = static_cast<astia::u8>(value);
        base[offset + 1] = static_cast<astia::u8>(value >> 8);
    }

    inline void put32(astia::u8* base, unsigned offset, unsigned value) {
        for (unsigned i = 0; i < 4; ++i) {
            base[offset + i] = static_cast<astia::u8>(value >> (i * 8));
        }
    }

    inline void put64(astia::u8* base, unsigned offset, astia::u64 value) {
        for (unsigned i = 0; i < 8; ++i) {
            base[offset + i] = static_cast<astia::u8>(value >> (i * 8));
        }
    }

    inline void write_capability(unsigned offset, unsigned next, unsigned length,
                                 unsigned type, unsigned bar, unsigned region_offset,
                                 unsigned region_length, unsigned multiplier = 0) {
        config[offset]     = 0x09;
        config[offset + 1] = static_cast<astia::u8>(next);
        config[offset + 2] = static_cast<astia::u8>(length);
        config[offset + 3] = static_cast<astia::u8>(type);
        config[offset + 4] = static_cast<astia::u8>(bar);

        put32(config, offset + 8, region_offset);
        put32(config, offset + 12, region_length);

        if (length >= 20)
            put32(config, offset + 16, multiplier);
    }

    inline void prepare_device() {
        for (unsigned i = 0; i < sizeof config; ++i) {
            config[i] = 0;
        }

        for (unsigned i = 0; i < sizeof bar_memory; ++i) {
            bar_memory[i] = 0;
        }

        config[0x34] = 0x40;

        write_capability(0x40, 0x50, 16, 1, 0, 0x000, 0x100);
        write_capability(0x50, 0x68, 20, 2, 0, 0x100, 0x100, 1);
        write_capability(0x68, 0x00, 16, 4, 0, 0x200, 0x100);

        put32(bar_memory, 0x04, 1);
        put16(bar_memory, 0x18, 8);
        put64(bar_memory, 0x200, 8);
    }

    inline void set_features(astia::u32 value) {
        put32(bar_memory, 0x04, value);
    }

    inline void set_queue_maximum(unsigned value) {
        put16(bar_memory, 0x18, value);
    }

    inline void set_capacity(astia::u64 sectors) {
        put64(bar_memory, 0x200, sectors);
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
        if (!virtio_test::host_dma || pages == 0)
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

    void dma_buffer::abandon() {
        _address  = nullptr;
        _physical = 0;
        _pages    = 0;
    }

    void dma_buffer::release() {
        if (_address != nullptr) {
            std::free(_address);

            _physical = 0;
            _address  = nullptr;
            _pages    = 0;
        }

        for (unsigned i = 0; i < virtio_test::released_dma_count; ++i) {
            if (virtio_test::released_dma[i] == this)
                return;
        }

        assert(virtio_test::released_dma_count <
               sizeof virtio_test::released_dma / sizeof virtio_test::released_dma[0]);

        virtio_test::released_dma[virtio_test::released_dma_count++] = this;

        ++virtio_test::dma_release_count;
    }

    void dma_buffer::swap(dma_buffer&) noexcept {}
}

namespace astia::hw {
    bool pci_enable_bus_master(pci_device& device) {
        device.command |= 1u << 2;
        device.bus_master_enabled = true;

        ++virtio_test::bus_master_enables;

        return true;
    }

    bool pci_disable_bus_master(pci_device& device) {
        ++virtio_test::bus_master_disables;

        if (!virtio_test::disable_bus_master_result)
            return false;

        device.command &= ~(1u << 2);
        device.bus_master_enabled = false;

        return true;
    }

    bool pci_disable_msix(pci_device&) {
        ++virtio_test::msix_disables;

        return virtio_test::disable_msix_result;
    }

    bool pci_map_bar(pci_device& device, u8 index) {
        if (!virtio_test::map_bar_result || device.bars[index].mapped_valid)
            return false;

        device.bars[index].mapped_valid = true;

        ++virtio_test::bar_maps;

        return true;
    }

    bool pci_unmap_bar(pci_device& device, u8 index) {
        if (!device.bars[index].mapped_valid)
            return false;

        ++virtio_test::bar_unmaps;

        if (!virtio_test::unmap_bar_result)
            return false;

        device.bars[index].mapped_valid = false;

        return true;
    }

    u64 pci_bar_mapped(const pci_device& device, u8 index) {
        return device.bars[index].mapped_valid
                   ? reinterpret_cast<u64>(virtio_test::bar_memory)
                   : 0;
    }

    u64 pci_bar_size(const pci_device&, u8) {
        return virtio_test::bar_size;
    }

    u32 pci_read32(const pci_device&, u16 offset) {
        const auto* bytes = virtio_test::config + offset;

        return static_cast<u32>(bytes[0]) | (static_cast<u32>(bytes[1]) << 8) |
               (static_cast<u32>(bytes[2]) << 16) | (static_cast<u32>(bytes[3]) << 24);
    }
}

namespace astia::arch {
    void cpu::relax() noexcept {}

    void cpu::full_fence() noexcept {}
} // namespace astia::arch

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, u32) {}

    void emit(level, const char*, u32) {}
} // namespace astia::log::detail
