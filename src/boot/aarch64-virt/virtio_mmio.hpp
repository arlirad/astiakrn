#pragma once

#include <astia/boot/aarch64/virt.hpp>
#include <astia/common.hpp>

// Minimal polled virtio-mmio block transport for the QEMU virt boot stage.
// It discovers the FDT `virtio,mmio` windows, initialises the first block
// device with a split virtqueue, and reads 512-byte sectors.  Interrupts and
// asynchronous completion are deliberately out of scope; the full kernel will
// grow a shared virtio core and reuse this transport.
namespace astia::boot::aarch64::virt::virtio {
    struct block_info {
        u64  base             = 0;
        u64  capacity_sectors = 0;
        bool ready            = false;
    };

    /// Probe the FDT virtio-mmio slots and initialise the first block device.
    bool init_block(const virtio_mmio_info* devices, u32 count, block_info& info);

    /// Read one 512-byte sector into `out`.
    bool read_sector(block_info& info, u64 sector, u8* out);
} // namespace astia::boot::aarch64::virt::virtio
