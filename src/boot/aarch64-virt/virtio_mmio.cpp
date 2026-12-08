#include "virtio_mmio.hpp"

#include <astia/atomic.hpp>

namespace astia::boot::aarch64::virt::virtio {
    namespace {
        // Virtio MMIO register window (Virtual I/O Device Specification,
        // 4.2.2 "MMIO Device Register Layout").  Version 1 (legacy) and
        // version 2 (virtio 1.0) share the magic/status/queue-notify block
        // but differ in feature and queue-address registers.
        constexpr u32 reg_magic               = 0x000;
        constexpr u32 reg_version             = 0x004;
        constexpr u32 reg_device_id           = 0x008;
        constexpr u32 reg_device_features     = 0x010;
        constexpr u32 reg_device_features_sel = 0x014;
        constexpr u32 reg_driver_features     = 0x020;
        constexpr u32 reg_driver_features_sel = 0x024;
        constexpr u32 reg_guest_features      = 0x014; // legacy only
        constexpr u32 reg_guest_page_size     = 0x028;
        constexpr u32 reg_queue_sel           = 0x030;
        constexpr u32 reg_queue_num_max       = 0x034;
        constexpr u32 reg_queue_num           = 0x038;
        constexpr u32 reg_queue_align         = 0x03c;
        constexpr u32 reg_queue_pfn           = 0x040;
        constexpr u32 reg_queue_ready         = 0x044;
        constexpr u32 reg_queue_notify        = 0x050;
        constexpr u32 reg_status              = 0x070;
        constexpr u32 reg_queue_desc_low      = 0x080;
        constexpr u32 reg_queue_desc_high     = 0x084;
        constexpr u32 reg_queue_driver_low    = 0x090;
        constexpr u32 reg_queue_driver_high   = 0x094;
        constexpr u32 reg_queue_device_low    = 0x0a0;
        constexpr u32 reg_queue_device_high   = 0x0a4;
        constexpr u32 reg_config              = 0x100;

        constexpr u32 mmio_magic          = 0x74726976; // "virt"
        constexpr u32 mmio_version_legacy = 1;
        constexpr u32 mmio_version_1_0    = 2;
        constexpr u32 device_id_block     = 2;

        constexpr u32 status_acknowledge = 1u << 0;
        constexpr u32 status_driver      = 1u << 1;
        constexpr u32 status_driver_ok   = 1u << 2;
        constexpr u32 status_features_ok = 1u << 3;
        constexpr u32 status_failed      = 1u << 7;

        constexpr u32 feature_version_1 = 1u << 0; // bit 32, selected by sel=1

        constexpr u32 queue_size = 8;
        constexpr u32 page_size  = 4096;

        constexpr u16 descriptor_next  = 1;
        constexpr u16 descriptor_write = 2;

        constexpr u32 request_in = 0;

        struct vring_desc {
            u64 addr;
            u32 len;
            u16 flags;
            u16 next;
        };

        struct vring_avail {
            u16 flags;
            u16 idx;
            u16 ring[queue_size];
        };

        struct vring_used_elem {
            u32 id;
            u32 len;
        };

        struct vring_used {
            u16             flags;
            u16             idx;
            vring_used_elem ring[queue_size];
        };

        // One contiguous ring image shared by both transports.  The used ring
        // sits on the next page so the legacy QueueAlign contract holds.
        constexpr usz desc_offset  = 0;
        constexpr usz avail_offset = queue_size * sizeof(vring_desc);
        constexpr usz used_offset  = page_size;

        struct queue_memory {
            alignas(page_size) u8 storage[page_size * 2];
            alignas(16) u8 header[16];
            alignas(16) u8 data[512];
            u8 status;
        };

        queue_memory queue{};
        u16          last_used = 0;

        [[nodiscard]] vring_desc* descriptors() {
            return reinterpret_cast<vring_desc*>(&queue.storage[desc_offset]);
        }

        [[nodiscard]] vring_avail* available() {
            return reinterpret_cast<vring_avail*>(&queue.storage[avail_offset]);
        }

        [[nodiscard]] vring_used* used_ring() {
            return reinterpret_cast<vring_used*>(&queue.storage[used_offset]);
        }

        [[nodiscard]] u32 read32(u64 base, u32 offset) {
            return *reinterpret_cast<volatile const u32*>(base + offset);
        }

        void write32(u64 base, u32 offset, u32 value) {
            *reinterpret_cast<volatile u32*>(base + offset) = value;
        }

        void dsb_sy() {
            __asm__ volatile("dsb sy" : : : "memory");
        }

        void zero_queue() {
            auto* bytes = reinterpret_cast<u8*>(&queue.storage[0]);

            for (usz index = 0; index < sizeof queue.storage; ++index) {
                bytes[index] = 0;
            }

            last_used = 0;
        }

        [[nodiscard]] u64 device_address(const void* pointer) {
            // The boot stage identity-maps its image, so the virtual address
            // is the physical address the device must use.
            return reinterpret_cast<u64>(pointer);
        }

        [[nodiscard]] bool init_modern(u64 base, u32 status) {
            write32(base, reg_device_features_sel, 1);

            const u32 features_high = read32(base, reg_device_features);

            write32(base, reg_device_features_sel, 0);
            (void) read32(base, reg_device_features);

            if ((features_high & feature_version_1) == 0)
                return false;

            write32(base, reg_driver_features_sel, 1);
            write32(base, reg_driver_features, feature_version_1);
            write32(base, reg_driver_features_sel, 0);
            write32(base, reg_driver_features, 0);

            status |= status_features_ok;

            write32(base, reg_status, status);

            if ((read32(base, reg_status) & status_features_ok) == 0)
                return false;

            write32(base, reg_queue_sel, 0);

            if (read32(base, reg_queue_num_max) < queue_size)
                return false;

            zero_queue();

            const u64 desc  = device_address(&queue.storage[desc_offset]);
            const u64 avail = device_address(&queue.storage[avail_offset]);
            const u64 used  = device_address(&queue.storage[used_offset]);

            write32(base, reg_queue_num, queue_size);
            write32(base, reg_queue_desc_low, static_cast<u32>(desc));
            write32(base, reg_queue_desc_high, static_cast<u32>(desc >> 32));
            write32(base, reg_queue_driver_low, static_cast<u32>(avail));
            write32(base, reg_queue_driver_high, static_cast<u32>(avail >> 32));
            write32(base, reg_queue_device_low, static_cast<u32>(used));
            write32(base, reg_queue_device_high, static_cast<u32>(used >> 32));
            write32(base, reg_queue_ready, 1);

            return true;
        }

        [[nodiscard]] bool init_legacy(u64 base) {
            (void) read32(base, reg_device_features);
            write32(base, reg_guest_features, 0);

            write32(base, reg_queue_sel, 0);

            if (read32(base, reg_queue_num_max) < queue_size)
                return false;

            zero_queue();

            const u64 phys = device_address(&queue.storage[0]);

            write32(base, reg_guest_page_size, page_size);
            write32(base, reg_queue_num, queue_size);
            write32(base, reg_queue_align, page_size);
            write32(base, reg_queue_pfn, static_cast<u32>(phys / page_size));

            return true;
        }
    } // namespace

    bool init_block(const virtio_mmio_info* devices, u32 count, block_info& info) {
        info = block_info{};

        if (devices == nullptr)
            return false;

        for (u32 index = 0; index < count; ++index) {
            const u64 base = devices[index].base;

            if (read32(base, reg_magic) != mmio_magic)
                continue;

            const u32 version = read32(base, reg_version);

            if (version != mmio_version_legacy && version != mmio_version_1_0)
                continue;

            if (read32(base, reg_device_id) != device_id_block)
                continue;

            write32(base, reg_status, 0);

            while (read32(base, reg_status) != 0) {
            }

            u32 status = status_acknowledge;

            write32(base, reg_status, status);

            status |= status_driver;

            write32(base, reg_status, status);

            const bool ready = version == mmio_version_legacy ? init_legacy(base)
                                                              : init_modern(base, status);
            if (!ready) {
                write32(base, reg_status, status_failed);
                continue;
            }

            status |= status_driver_ok;

            write32(base, reg_status, status);

            const u32 capacity_low  = read32(base, reg_config + 0);
            const u32 capacity_high = read32(base, reg_config + 4);

            info.base = base;
            info.capacity_sectors =
                (static_cast<u64>(capacity_high) << 32) | capacity_low;
            info.ready = true;

            return true;
        }

        return false;
    }

    bool read_sector(block_info& info, u64 sector, u8* out) {
        if (!info.ready || out == nullptr)
            return false;

        for (u32 index = 0; index < 4; ++index) {
            queue.header[index] = static_cast<u8>(request_in >> (index * 8));
        }

        for (u32 index = 0; index < 4; ++index) {
            queue.header[4 + index] = 0;
        }

        for (u32 index = 0; index < 8; ++index) {
            queue.header[8 + index] = static_cast<u8>(sector >> (index * 8));
        }

        queue.status = 0xff;

        vring_desc* desc = descriptors();

        desc[0] = {device_address(&queue.header[0]), 16, descriptor_next, 1};
        desc[1] = {device_address(&queue.data[0]), 512,
                   static_cast<u16>(descriptor_next | descriptor_write), 2};
        desc[2] = {device_address(&queue.status), 1, descriptor_write, 0};

        vring_avail* avail = available();

        const u16 avail_index = avail->idx;
        const u16 slot        = avail_index % queue_size;

        avail->ring[slot] = 0;

        astia::atomic_thread_fence(memory_order::release);

        astia::atomic_ref<u16> avail_index_ref(avail->idx);

        avail_index_ref.store(static_cast<u16>(avail_index + 1), memory_order::release);
        dsb_sy();

        write32(info.base, reg_queue_notify, 0);
        dsb_sy();

        vring_used* used = used_ring();

        astia::atomic_ref<u16> used_index_ref(used->idx);

        constexpr u64 spin_limit = 200000000;
        u64           spin       = 0;

        while (used_index_ref.load(memory_order::acquire) == last_used &&
               spin < spin_limit) {
            ++spin;
        }

        const u16 used_index = used_index_ref.load(memory_order::acquire);
        if (used_index == last_used)
            return false;

        last_used = used_index;

        dsb_sy();

        if (queue.status != 0)
            return false;

        for (u32 index = 0; index < 512; ++index) {
            out[index] = queue.data[index];
        }

        return true;
    }
} // namespace astia::boot::aarch64::virt::virtio
