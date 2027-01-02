#include "virtio_gpu.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/phys_region.hpp>

namespace astia::gfx {
    namespace {
        using logs = astia::log::context<"gfx">::child<"virtio">;

        constexpr u16 virtio_vendor           = 0x1af4;
        constexpr u16 virtio_gpu_modern       = 0x1050;
        constexpr u16 virtio_gpu_transitional = 0x1040;
        constexpr u8  pci_cap_vendor          = 0x09;
        constexpr u8  cap_common              = 1;
        constexpr u8  cap_notify              = 2;
        constexpr u8  cap_device              = 4;
        constexpr u8  cap_shared_memory       = 8;
        constexpr u8  shm_id_host_visible     = 1;
        constexpr u8  status_acknowledge      = 1;
        constexpr u8  status_driver           = 2;
        constexpr u8  status_driver_ok        = 4;
        constexpr u8  status_features_ok      = 8;

        constexpr u32 feature_virgl      = 0;
        constexpr u32 feature_edid       = 1;
        constexpr u32 feature_uuid       = 2;
        constexpr u32 feature_blob       = 3;
        constexpr u32 feature_ctx_init   = 4;
        constexpr u32 feature_blob_align = 5;
        constexpr u32 feature_version_1  = 32;

        // Features this engine negotiates and implements.
        constexpr u64 supported_features =
            (u64{1} << feature_virgl) | (u64{1} << feature_blob) |
            (u64{1} << feature_ctx_init) | (u64{1} << feature_version_1);

        constexpr u32 header_bytes             = 24;
        constexpr u32 cmd_get_display_info     = 0x0100;
        constexpr u32 cmd_resource_unref       = 0x0102;
        constexpr u32 cmd_get_capset_info      = 0x0108;
        constexpr u32 cmd_get_capset           = 0x0109;
        constexpr u32 cmd_resource_create_blob = 0x010C;
        constexpr u32 cmd_ctx_create           = 0x0200;
        constexpr u32 cmd_ctx_destroy          = 0x0201;
        constexpr u32 cmd_ctx_attach_resource  = 0x0202;
        constexpr u32 cmd_ctx_detach_resource  = 0x0203;
        constexpr u32 cmd_submit_3d            = 0x0207;
        constexpr u32 cmd_resource_map_blob    = 0x0208;
        constexpr u32 cmd_resource_unmap_blob  = 0x0209;
        constexpr u32 resp_ok_nodata           = 0x1100;
        constexpr u32 resp_ok_capset_info      = 0x1102;
        constexpr u32 resp_ok_capset           = 0x1103;
        constexpr u32 resp_ok_map_info         = 0x1106;
        constexpr u32 flag_fence               = 1u << 0;
        constexpr u32 flag_info_ring_idx       = 1u << 1;

        template <typename T>
        T read_field(const volatile void* base, u32 offset) {
            return *reinterpret_cast<const volatile T*>(
                static_cast<const volatile u8*>(base) + offset);
        }

        template <typename T>
        void write_field(volatile void* base, u32 offset, T value) {
            *reinterpret_cast<volatile T*>(static_cast<volatile u8*>(base) + offset) =
                value;
        }

        void copy_bytes(void* destination, const void* source, usz bytes) {
            auto*       out = static_cast<u8*>(destination);
            const auto* in  = static_cast<const u8*>(source);

            for (usz i = 0; i < bytes; ++i) {
                out[i] = in[i];
            }
        }

        u32 align4(u32 value) {
            return (value + 3u) & ~3u;
        }

        u32 page_round(u32 bytes) {
            if (bytes == 0)
                return 1;

            return static_cast<u32>((bytes + astia::mm::page_size - 1) /
                                    astia::mm::page_size);
        }

        void write_u32(u8* destination, u32 offset, u32 value) {
            destination[offset + 0] = static_cast<u8>(value & 0xff);
            destination[offset + 1] = static_cast<u8>((value >> 8) & 0xff);
            destination[offset + 2] = static_cast<u8>((value >> 16) & 0xff);
            destination[offset + 3] = static_cast<u8>((value >> 24) & 0xff);
        }

        u32 read_u32(const u8* source, u32 offset) {
            return static_cast<u32>(source[offset]) |
                   (static_cast<u32>(source[offset + 1]) << 8) |
                   (static_cast<u32>(source[offset + 2]) << 16) |
                   (static_cast<u32>(source[offset + 3]) << 24);
        }
    } // namespace

    bool virtio_gpu_engine::read_bar(u8 index, u64& base) const {
        if (index >= 6)
            return false;

        u32 low = 0;

        if (!hw::pci_config_read32(_address, static_cast<u16>(0x10 + index * 4), low))
            return false;

        if ((low & 1u) != 0)
            return false;

        base = low & ~u64{0xF};

        if (((low >> 1) & 3u) == 2) {
            if (index + 1 >= 6)
                return false;

            u32 high = 0;

            if (!hw::pci_config_read32(_address, static_cast<u16>(0x10 + (index + 1) * 4),
                                       high))
                return false;

            base |= static_cast<u64>(high) << 32;
        }

        return base != 0;
    }

    bool virtio_gpu_engine::map_capabilities() {
        u16 status = 0;

        if (!hw::pci_config_read16(_address, 0x06, status) || (status & (1u << 4)) == 0)
            return false;

        u8 pointer = 0;

        if (!hw::pci_config_read8(_address, 0x34, pointer) || pointer == 0 ||
            pointer == 0xff)
            return false;

        bool common  = false;
        bool notify  = false;
        bool device  = false;
        bool hostmem = false;
        bool visited[256]{};

        for (u32 step = 0; step < 48 && pointer >= 0x40 && pointer <= 0xfc &&
                           (pointer & 3u) == 0 && !visited[pointer];
             ++step) {
            visited[pointer] = true;

            u8 id     = 0;
            u8 next   = 0;
            u8 length = 0;

            if (!hw::pci_config_read8(_address, pointer, id) ||
                !hw::pci_config_read8(_address, static_cast<u16>(pointer + 1), next) ||
                !hw::pci_config_read8(_address, static_cast<u16>(pointer + 2), length))
                return false;

            if (id == pci_cap_vendor && length >= 16) {
                u8  type          = 0;
                u8  bar           = 0;
                u8  sub_id        = 0;
                u32 offset        = 0;
                u32 region_length = 0;

                if (!hw::pci_config_read8(_address, static_cast<u16>(pointer + 3),
                                          type) ||
                    !hw::pci_config_read8(_address, static_cast<u16>(pointer + 4), bar) ||
                    !hw::pci_config_read8(_address, static_cast<u16>(pointer + 5),
                                          sub_id) ||
                    !hw::pci_config_read32(_address, static_cast<u16>(pointer + 8),
                                           offset) ||
                    !hw::pci_config_read32(_address, static_cast<u16>(pointer + 12),
                                           region_length))
                    return false;

                if (type == cap_shared_memory) {
                    if (!hostmem && sub_id == shm_id_host_visible) {
                        u64 shm_offset = offset;
                        u64 shm_length = region_length;

                        if (length >= 24) {
                            u32 offset_high = 0;
                            u32 length_high = 0;

                            if (!hw::pci_config_read32(_address,
                                                       static_cast<u16>(pointer + 16),
                                                       offset_high) ||
                                !hw::pci_config_read32(_address,
                                                       static_cast<u16>(pointer + 20),
                                                       length_high))
                                return false;

                            shm_offset |= static_cast<u64>(offset_high) << 32;
                            shm_length |= static_cast<u64>(length_high) << 32;
                        }

                        u64 base = 0;

                        if (!read_bar(bar, base) || shm_length == 0 ||
                            shm_offset > ~u64{0} - shm_length ||
                            base > ~u64{0} - shm_offset)
                            return false;

                        _hostmem_physical = base + shm_offset;
                        _hostmem_length   = shm_length;
                        hostmem           = true;
                    }
                }
                else {
                    region* target = nullptr;

                    if (type == cap_common && !common) {
                        target = &_common;
                        common = true;
                    }
                    else if (type == cap_notify && !notify) {
                        target = &_notify;
                        notify = true;

                        if (length >= 20) {
                            if (!hw::pci_config_read32(_address,
                                                       static_cast<u16>(pointer + 16),
                                                       _notify_multiplier))
                                return false;
                        }
                    }
                    else if (type == cap_device && !device) {
                        target = &_device_cfg;
                        device = true;
                    }

                    if (target != nullptr) {
                        u64 base = 0;

                        if (!read_bar(bar, base) || region_length == 0)
                            return false;

                        auto mapped = hw::mmio_mapping::map(base + offset, region_length);
                        if (!mapped)
                            return false;

                        target->mapping = static_cast<hw::mmio_mapping&&>(mapped.value);
                        target->length  = region_length;
                    }
                }
            }

            pointer = next;
        }

        if (hostmem)
            logs::info("host visible window physical=%llx length=%llx",
                       static_cast<unsigned long long>(_hostmem_physical),
                       static_cast<unsigned long long>(_hostmem_length));

        return common && notify;
    }

    bool virtio_gpu_engine::read_device_config() {
        if (_device_cfg.mapping.base() == nullptr || _device_cfg.length < 12)
            return false;

        volatile void* config = _device_cfg.mapping.base();

        _num_scanouts = read_field<u32>(config, 8);
        _num_capsets  = read_field<u32>(config, 12);

        if ((_features & (u64{1} << feature_blob_align)) != 0 && _device_cfg.length >= 20)
            _blob_alignment = read_field<u32>(config, 16);

        return true;
    }

    bool virtio_gpu_engine::configure_control_queue() {
        volatile void* common = _common.mapping.base();

        write_field<u16>(common, 0x16, 0);

        const u16 maximum = read_field<u16>(common, 0x18);
        if (maximum == 0)
            return false;

        u16 size = maximum < 8 ? maximum : 8;

        while (size > 1 && (size & (size - 1u)) != 0) {
            size = static_cast<u16>(size & (size - 1u));
        }

        if (size < 4)
            return false;

        _queue_size = size;

        const u32 descriptor_offset = 0;
        const u32 available_offset  = static_cast<u32>(size) * 16;
        const u32 used_offset =
            align4(available_offset + 6u + static_cast<u32>(size) * 2u);

        if (used_offset + 6u + static_cast<u32>(size) * 8u > astia::mm::page_size)
            return false;

        _queue_frame =
            astia::mm::kernel_frames().alloc(1, astia::mm::frame_flags::zeroed);

        if (_queue_frame == astia::mm::allocator::invalid_frame)
            return false;

        if (!_queue_mapping.map(_queue_frame, astia::mm::page_size,
                                astia::mm::mapping_flags::present |
                                    astia::mm::mapping_flags::writable |
                                    astia::mm::mapping_flags::global |
                                    astia::mm::mapping_flags::no_execute)) {
            astia::mm::kernel_frames().release(_queue_frame, 1);

            _queue_frame = astia::mm::allocator::invalid_frame;

            return false;
        }

        _queue_memory = static_cast<u8*>(_queue_mapping.mapped_address());

        write_field<u16>(common, 0x18, size);
        write_field<u16>(common, 0x1a, 0xffff);
        write_field<u64>(common, 0x20, _queue_frame + descriptor_offset);
        write_field<u64>(common, 0x28, _queue_frame + available_offset);
        write_field<u64>(common, 0x30, _queue_frame + used_offset);

        const u16 notify_off = read_field<u16>(common, 0x1e);

        _notify_offset = static_cast<u64>(notify_off) * _notify_multiplier;

        if (_notify_offset + 2u > _notify.length)
            return false;

        write_field<u16>(common, 0x1c, 1);

        if (read_field<u16>(common, 0x1c) != 1)
            return false;

        return true;
    }

    bool virtio_gpu_engine::command(u32 type, const command_header& header,
                                    const void* part1, u32 part1_bytes, const void* part2,
                                    u32 part2_bytes, void* response,
                                    u32 response_capacity, u32& response_bytes) {
        if (!_present || _queue_memory == nullptr || response_capacity < header_bytes ||
            response_capacity > 0x40000)
            return false;

        if (part1_bytes > 0x100000 || part2_bytes > 0x100000 ||
            part1_bytes + part2_bytes > 0x100000)
            return false;

        const u32 payload_bytes  = part1_bytes + part2_bytes;
        const u32 request_bytes  = header_bytes + payload_bytes;
        const u32 request_pages  = page_round(request_bytes);
        const u32 response_pages = page_round(response_capacity);

        const u64 request_frame = astia::mm::kernel_frames().alloc(
            request_pages, astia::mm::frame_flags::zeroed);

        if (request_frame == astia::mm::allocator::invalid_frame)
            return false;

        const u64 response_frame = astia::mm::kernel_frames().alloc(
            response_pages, astia::mm::frame_flags::zeroed);

        if (response_frame == astia::mm::allocator::invalid_frame) {
            astia::mm::kernel_frames().release(request_frame, request_pages);

            return false;
        }

        astia::mm::kernel_mapping request_mapping;
        astia::mm::kernel_mapping response_mapping;
        constexpr auto            buffer_flags =
            astia::mm::mapping_flags::present | astia::mm::mapping_flags::writable |
            astia::mm::mapping_flags::global | astia::mm::mapping_flags::no_execute;

        if (!request_mapping.map(request_frame, request_pages * astia::mm::page_size,
                                 buffer_flags) ||
            !response_mapping.map(response_frame, response_pages * astia::mm::page_size,
                                  buffer_flags)) {
            response_mapping.release();
            request_mapping.release();
            astia::mm::kernel_frames().release(response_frame, response_pages);
            astia::mm::kernel_frames().release(request_frame, request_pages);

            return false;
        }

        auto* request_memory  = static_cast<u8*>(request_mapping.mapped_address());
        auto* response_memory = static_cast<u8*>(response_mapping.mapped_address());

        write_u32(request_memory, 0, type);
        write_u32(request_memory, 4, header.flags);
        write_u32(request_memory, 8, static_cast<u32>(header.fence_id));
        write_u32(request_memory, 12, static_cast<u32>(header.fence_id >> 32));
        write_u32(request_memory, 16, header.ctx_id);

        request_memory[20] = header.ring_idx;
        request_memory[21] = 0;
        request_memory[22] = 0;
        request_memory[23] = 0;

        if (part1 != nullptr && part1_bytes != 0)
            copy_bytes(request_memory + header_bytes, part1, part1_bytes);

        if (part2 != nullptr && part2_bytes != 0)
            copy_bytes(request_memory + header_bytes + part1_bytes, part2, part2_bytes);

        const u32 descriptor_offset = 0;
        const u32 available_offset  = static_cast<u32>(_queue_size) * 16;
        const u32 used_offset =
            align4(available_offset + 6u + static_cast<u32>(_queue_size) * 2u);

        // Descriptor 0: request (driver -> device), descriptor 1: response.
        write_field<u64>(_queue_memory, descriptor_offset + 0, request_frame);
        write_field<u32>(_queue_memory, descriptor_offset + 8, request_bytes);
        write_field<u16>(_queue_memory, descriptor_offset + 12, 1u);
        write_field<u16>(_queue_memory, descriptor_offset + 14, 1u);

        write_field<u64>(_queue_memory, descriptor_offset + 16, response_frame);
        write_field<u32>(_queue_memory, descriptor_offset + 24, response_capacity);
        write_field<u16>(_queue_memory, descriptor_offset + 28, 2u);
        write_field<u16>(_queue_memory, descriptor_offset + 30, 0u);

        const u16 slot = static_cast<u16>(_avail_index % _queue_size);

        write_field<u16>(_queue_memory,
                         available_offset + 4u + static_cast<u32>(slot) * 2u, 0u);
        astia::arch::cpu::store_fence();
        ++_avail_index;
        write_field<u16>(_queue_memory, available_offset + 2u, _avail_index);
        astia::arch::cpu::store_fence();

        write_field<u16>(_notify.mapping.base(), static_cast<u32>(_notify_offset), 0u);

        const u32 used   = used_offset;
        const u16 target = static_cast<u16>(_used_index + 1u);

        bool completed = false;

        for (u32 spin = 0; spin < 200000000u; ++spin) {
            if (read_field<u16>(const_cast<const u8*>(_queue_memory), used + 2u) ==
                target) {
                completed = true;

                break;
            }

            astia::arch::cpu::relax();
        }

        if (!completed) {
            response_mapping.release();
            request_mapping.release();
            astia::mm::kernel_frames().release(response_frame, response_pages);
            astia::mm::kernel_frames().release(request_frame, request_pages);

            return false;
        }

        const u16 used_slot = static_cast<u16>(_used_index % _queue_size);
        const u32 used_length =
            read_field<u32>(const_cast<const u8*>(_queue_memory),
                            used + 4u + static_cast<u32>(used_slot) * 8u + 4u);

        _used_index = target;

        response_bytes =
            used_length < response_capacity ? used_length : response_capacity;

        if (response != nullptr && response_bytes != 0)
            copy_bytes(response, response_memory, response_bytes);

        response_mapping.release();
        request_mapping.release();
        astia::mm::kernel_frames().release(response_frame, response_pages);
        astia::mm::kernel_frames().release(request_frame, request_pages);

        return true;
    }

    bool virtio_gpu_engine::command(u32 type, const command_header& header,
                                    const void* payload, u32 payload_bytes,
                                    void* response, u32 response_capacity,
                                    u32& response_bytes) {
        return command(type, header, payload, payload_bytes, nullptr, 0, response,
                       response_capacity, response_bytes);
    }

    bool virtio_gpu_engine::expect_nodata(u32 type, const command_header& header,
                                          const void* part1, u32 part1_bytes,
                                          const void* part2, u32 part2_bytes) {
        u8  response[header_bytes]{};
        u32 response_bytes = 0;

        if (!command(type, header, part1, part1_bytes, part2, part2_bytes, response,
                     sizeof response, response_bytes))
            return false;

        return response_bytes >= header_bytes && read_u32(response, 0) == resp_ok_nodata;
    }

    bool virtio_gpu_engine::allocate_hostmem(u64 size, u64& offset) const {
        const u64 page = mm::phys_region::frame_size;

        if (size == 0 || _hostmem_length == 0 || size > ~u64{0} - (page - 1))
            return false;

        const u64 rounded = (size + page - 1) & ~(page - 1);

        if (rounded == 0 || rounded > _hostmem_length)
            return false;

        u64 candidate = 0;

        while (candidate <= _hostmem_length - rounded) {
            bool conflict = false;
            u64  next     = candidate;

            for (const object_slot& slot : _objects) {
                if (!slot.used || slot.hostmem_size == 0)
                    continue;

                const u64 begin = slot.hostmem_offset;
                const u64 end   = begin + slot.hostmem_size;

                if (candidate < end && begin < candidate + rounded) {
                    conflict = true;
                    next     = (end + page - 1) & ~(page - 1);

                    break;
                }
            }

            if (!conflict) {
                offset = candidate;

                return true;
            }

            if (next <= candidate)
                return false;

            candidate = next;
        }

        return false;
    }

    u32 virtio_gpu_engine::allocate_resource_id() {
        for (u32 tries = 0; tries < max_objects * 2; ++tries) {
            const u32 id = _next_resource_id++;
            if (id == 0)
                continue;

            bool in_use = false;

            for (const object_slot& slot : _objects) {
                if (slot.used && slot.resource_id == id) {
                    in_use = true;

                    break;
                }
            }

            if (!in_use)
                return id;
        }

        return 0;
    }

    bool virtio_gpu_engine::enumerate_capsets() {
        if (_num_capsets == 0)
            return true;

        const u32 count = _num_capsets < max_capsets ? _num_capsets : max_capsets;
        u8        response[64]{};

        for (u32 index = 0; index < count; ++index) {
            u8  payload[8]{};
            u32 response_bytes = 0;

            write_u32(payload, 0, index);

            const command_header header{};

            if (!command(cmd_get_capset_info, header, payload, sizeof payload, response,
                         sizeof response, response_bytes) ||
                response_bytes < header_bytes + 16 ||
                read_u32(response, 0) != resp_ok_capset_info) {
                logs::warning("GET_CAPSET_INFO failed index=%u",
                              static_cast<unsigned>(index));

                break;
            }

            gpu_capset_info info{};

            info.id          = read_u32(response, header_bytes + 0);
            info.max_version = read_u32(response, header_bytes + 4);
            info.max_size    = read_u32(response, header_bytes + 8);

            if (info.id == 0) {
                logs::warning("capset %u has invalid id", static_cast<unsigned>(index));

                continue;
            }

            _capsets[_capset_count++] = info;

            logs::info("capset %u: id=%u max_version=%u max_size=%u",
                       static_cast<unsigned>(index), static_cast<unsigned>(info.id),
                       static_cast<unsigned>(info.max_version),
                       static_cast<unsigned>(info.max_size));
        }

        return true;
    }

    bool virtio_gpu_engine::create_object(const gpu_object_desc& desc,
                                          gpu_object_info&       info) {
        if (!_present || desc.size == 0 || desc.size > 0xffffffffULL)
            return false;

        const u32 memory = static_cast<u32>(desc.memory);

        if (memory != static_cast<u32>(gpu_object_memory::guest) &&
            memory != static_cast<u32>(gpu_object_memory::host) &&
            memory != static_cast<u32>(gpu_object_memory::host_guest))
            return false;

        if ((desc.flags & static_cast<u32>(gpu_object_flag::cross_device)) != 0)
            return false;

        u32 slot_index = max_objects;

        for (u32 index = 0; index < max_objects; ++index) {
            if (!_objects[index].used) {
                slot_index = index;

                break;
            }
        }

        if (slot_index == max_objects)
            return false;

        const u32 resource_id = allocate_resource_id();
        if (resource_id == 0)
            return false;

        const bool guest       = desc.memory != gpu_object_memory::host;
        const bool host_memory = !guest;
        const bool mappable =
            (desc.flags & static_cast<u32>(gpu_object_flag::mappable)) != 0;

        u64 hostmem_offset = 0;
        u64 hostmem_size   = 0;

        mm::phys_region* region = nullptr;

        if (host_memory) {
            if (desc.context == 0 || _hostmem_length == 0 ||
                !allocate_hostmem(desc.size, hostmem_offset))
                return false;

            hostmem_size = (desc.size + mm::phys_region::frame_size - 1) &
                           ~(mm::phys_region::frame_size - 1);

            const usz pages =
                static_cast<usz>(hostmem_size / mm::phys_region::frame_size);

            region =
                mm::phys_region::map_external(_hostmem_physical + hostmem_offset, pages);

            if (region == nullptr)
                return false;
        }
        else {
            const usz pages =
                static_cast<usz>((desc.size + mm::phys_region::frame_size - 1) /
                                 mm::phys_region::frame_size);

            region = mm::phys_region::create(pages, true);

            if (region == nullptr)
                return false;
        }

        u8 body[32]{};

        write_u32(body, 0, resource_id);
        write_u32(body, 4, memory);
        write_u32(body, 8, desc.flags);
        write_u32(body, 12, guest ? 1u : 0u);
        write_u32(body, 16, static_cast<u32>(desc.blob_id));
        write_u32(body, 20, static_cast<u32>(desc.blob_id >> 32));
        write_u32(body, 24, static_cast<u32>(desc.size));
        write_u32(body, 28, static_cast<u32>(desc.size >> 32));

        u8 entry[16]{};

        if (guest) {
            const u64 base = region->base();

            write_u32(entry, 0, static_cast<u32>(base));
            write_u32(entry, 4, static_cast<u32>(base >> 32));
            write_u32(entry, 8, static_cast<u32>(desc.size));
            write_u32(entry, 12, 0);
        }

        command_header header{};

        header.ctx_id = desc.context;

        const bool ok = expect_nodata(cmd_resource_create_blob, header, body, sizeof body,
                                      guest ? entry : nullptr, guest ? sizeof entry : 0);

        if (!ok) {
            region->release();

            return false;
        }

        bool hostmem_mapped = false;

        if (host_memory && mappable) {
            u8 map_body[16]{};

            write_u32(map_body, 0, resource_id);
            write_u32(map_body, 8, static_cast<u32>(hostmem_offset));
            write_u32(map_body, 12, static_cast<u32>(hostmem_offset >> 32));

            u8  map_response[header_bytes + 8]{};
            u32 map_response_bytes = 0;

            const command_header map_header{};

            const bool mapped =
                command(cmd_resource_map_blob, map_header, map_body, sizeof map_body,
                        map_response, sizeof map_response, map_response_bytes) &&
                map_response_bytes >= header_bytes &&
                read_u32(map_response, 0) == resp_ok_map_info;

            if (!mapped) {
                const command_header unref_header{};

                u8 unref[8]{};

                write_u32(unref, 0, resource_id);
                (void) expect_nodata(cmd_resource_unref, unref_header, unref,
                                     sizeof unref, nullptr, 0);
                region->release();

                return false;
            }

            hostmem_mapped = true;
        }

        if (desc.context != 0) {
            u8 attach[8]{};

            write_u32(attach, 0, resource_id);

            command_header attach_header{};

            attach_header.ctx_id = desc.context;

            if (!expect_nodata(cmd_ctx_attach_resource, attach_header, attach,
                               sizeof attach, nullptr, 0)) {
                const command_header unmap_header{};

                if (hostmem_mapped)
                    (void) expect_nodata(cmd_resource_unmap_blob, unmap_header, body,
                                         sizeof body, nullptr, 0);

                const command_header unref_header{};

                u8 unref[8]{};

                write_u32(unref, 0, resource_id);
                (void) expect_nodata(cmd_resource_unref, unref_header, unref,
                                     sizeof unref, nullptr, 0);

                region->release();

                return false;
            }
        }

        object_slot& slot = _objects[slot_index];

        slot.used           = true;
        slot.handle         = resource_id;
        slot.resource_id    = resource_id;
        slot.context        = desc.context;
        slot.region         = region;
        slot.hostmem_offset = hostmem_offset;
        slot.hostmem_size   = hostmem_size;
        slot.hostmem_mapped = hostmem_mapped;

        info.handle      = resource_id;
        info.resource_id = resource_id;
        info.size        = desc.size;

        return true;
    }

    void virtio_gpu_engine::destroy_object(u32 handle) {
        if (handle == 0)
            return;

        object_slot* found = nullptr;

        for (object_slot& slot : _objects) {
            if (slot.used && slot.handle == handle) {
                found = &slot;

                break;
            }
        }

        if (found == nullptr)
            return;

        u8 body[8]{};

        write_u32(body, 0, found->resource_id);

        if (found->context != 0) {
            command_header detach_header{};

            detach_header.ctx_id = found->context;

            (void) expect_nodata(cmd_ctx_detach_resource, detach_header, body,
                                 sizeof body, nullptr, 0);
        }

        if (found->hostmem_mapped) {
            const command_header unmap_header{};

            (void) expect_nodata(cmd_resource_unmap_blob, unmap_header, body, sizeof body,
                                 nullptr, 0);
        }

        const command_header header{};

        (void) expect_nodata(cmd_resource_unref, header, body, sizeof body, nullptr, 0);

        if (found->region != nullptr)
            found->region->release();

        found->used           = false;
        found->handle         = 0;
        found->resource_id    = 0;
        found->context        = 0;
        found->region         = nullptr;
        found->hostmem_offset = 0;
        found->hostmem_size   = 0;
        found->hostmem_mapped = false;
    }

    mm::phys_region* virtio_gpu_engine::object_region(u32 handle) {
        for (object_slot& slot : _objects) {
            if (slot.used && slot.handle == handle && slot.region != nullptr) {
                if (slot.region->retain_ref())
                    return slot.region;

                return nullptr;
            }
        }

        return nullptr;
    }

    u32 virtio_gpu_engine::create_context(const gpu_context_desc& desc) {
        if (!_present || !supports(feature_virgl))
            return 0;

        const u32 capset = desc.capset & 0xffu;

        if (capset != 0 && !supports(feature_ctx_init))
            return 0;

        u32 id = _next_context_id++;
        if (id == 0)
            id = _next_context_id++;

        u8 body[72]{};

        const char* name = "linuxdrm";

        u32 nlen = 8;

        if (desc.params != nullptr && desc.params_size != 0) {
            const auto* source = static_cast<const u8*>(desc.params);

            nlen = static_cast<u32>(desc.params_size < 63 ? desc.params_size : 63);

            for (u32 i = 0; i < nlen; ++i) {
                body[8 + i] = source[i];
            }
        }
        else {
            for (u32 i = 0; i < nlen; ++i) {
                body[8 + i] = static_cast<u8>(name[i]);
            }
        }

        write_u32(body, 0, nlen);
        write_u32(body, 4, capset);

        command_header header{};

        header.ctx_id = id;

        if (!expect_nodata(cmd_ctx_create, header, body, sizeof body, nullptr, 0))
            return 0;

        return id;
    }

    void virtio_gpu_engine::destroy_context(u32 context) {
        if (!_present || context == 0)
            return;

        command_header header{};

        header.ctx_id = context;

        (void) expect_nodata(cmd_ctx_destroy, header, nullptr, 0, nullptr, 0);
    }

    bool virtio_gpu_engine::submit(const gpu_submit& request, u32& fence) {
        if (!_present || !supports(feature_virgl) || request.command_bytes > 0x100000 ||
            (request.command_bytes != 0 && request.commands == nullptr))
            return false;

        u64 fence_id = _next_fence_id++;
        if (fence_id == 0)
            fence_id = _next_fence_id++;

        u8 body[8]{};

        write_u32(body, 0, static_cast<u32>(request.command_bytes));
        write_u32(body, 4, 0);

        command_header header{};

        header.flags    = flag_fence;
        header.fence_id = fence_id;
        header.ctx_id   = request.context;
        header.ring_idx = static_cast<u8>(request.ring_idx & 0xffu);

        if (header.ring_idx != 0)
            header.flags |= flag_info_ring_idx;

        u8  response[header_bytes]{};
        u32 response_bytes = 0;

        if (!command(cmd_submit_3d, header, body, sizeof body, request.commands,
                     static_cast<u32>(request.command_bytes), response, sizeof response,
                     response_bytes) ||
            response_bytes < header_bytes || read_u32(response, 0) != resp_ok_nodata)
            return false;

        u32 slot_index = max_fences;

        for (u32 index = 0; index < max_fences; ++index) {
            if (!_fences[index].used) {
                slot_index = index;

                break;
            }
        }

        if (slot_index == max_fences)
            return false;

        fence_slot& slot = _fences[slot_index];

        slot.used     = true;
        slot.signaled = true;
        slot.id       = fence_id;
        fence         = slot_index + 1;

        return true;
    }

    bool virtio_gpu_engine::fence_signaled(u32 fence) const {
        if (fence == 0 || fence > max_fences)
            return false;

        const fence_slot& slot = _fences[fence - 1];

        return slot.used && slot.signaled;
    }

    void virtio_gpu_engine::destroy_fence(u32 fence) {
        if (fence == 0 || fence > max_fences)
            return;

        fence_slot& slot = _fences[fence - 1];

        slot.used     = false;
        slot.signaled = false;
        slot.id       = 0;
    }

    bool virtio_gpu_engine::initialize(hw::pci_bdf address) {
        _address = address;

        u32 identity = 0;

        if (!hw::pci_config_read32(address, 0, identity))
            return false;

        _vendor = static_cast<u16>(identity & 0xffff);
        _device = static_cast<u16>(identity >> 16);

        if (_vendor != virtio_vendor ||
            (_device != virtio_gpu_modern && _device != virtio_gpu_transitional))
            return false;

        u32 command_register = 0;

        if (!hw::pci_config_read32(address, 4, command_register))
            return false;

        command_register |= 0x6;

        if (!hw::pci_config_write32(address, 4, command_register))
            return false;

        if (!map_capabilities())
            return false;

        volatile void* common = _common.mapping.base();

        write_field<u8>(common, 0x14, 0);

        bool reset = false;

        for (u32 spin = 0; spin < 100000; ++spin) {
            if (read_field<u8>(common, 0x14) == 0) {
                reset = true;

                break;
            }

            astia::arch::cpu::relax();
        }

        if (!reset)
            return false;

        write_field<u8>(common, 0x14, status_acknowledge | status_driver);

        write_field<u32>(common, 0x08, 0);
        write_field<u32>(common, 0x0c, 0);
        write_field<u32>(common, 0x08, 1);

        const u32 offered_low = read_field<u32>(common, 0x04);

        write_field<u32>(common, 0x08, 0);
        write_field<u32>(common, 0x00, 1);

        const u32 offered_high = read_field<u32>(common, 0x04);

        const u64 offered =
            static_cast<u64>(offered_low) | (static_cast<u64>(offered_high) << 32);

        if ((offered & (u64{1} << feature_version_1)) == 0)
            return false;

        const u64 accepted =
            (offered & supported_features) | (u64{1} << feature_version_1);

        write_field<u32>(common, 0x08, 0);
        write_field<u32>(common, 0x0c, static_cast<u32>(accepted));
        write_field<u32>(common, 0x08, 1);
        write_field<u32>(common, 0x0c, static_cast<u32>(accepted >> 32));

        write_field<u8>(common, 0x14,
                        status_acknowledge | status_driver | status_features_ok);

        const u8 status = read_field<u8>(common, 0x14);

        if ((status & status_features_ok) == 0)
            return false;

        _features = accepted;

        (void) read_device_config();

        if (!configure_control_queue())
            return false;

        write_field<u8>(common, 0x14,
                        status_acknowledge | status_driver | status_features_ok |
                            status_driver_ok);

        _present = true;

        if (!enumerate_capsets()) {
            _present = false;

            return false;
        }

        u8  display_response[512]{};
        u32 response_bytes = 0;

        const command_header header{};

        (void) command(cmd_get_display_info, header, nullptr, 0, display_response,
                       sizeof display_response, response_bytes);

        logs::info("initialized features=%llx device=%x scanouts=%u capsets=%u mask=%x",
                   static_cast<unsigned long long>(_features),
                   static_cast<unsigned>(_device), static_cast<unsigned>(_num_scanouts),
                   static_cast<unsigned>(_capset_count),
                   static_cast<unsigned>(capset_id_mask()));

        return true;
    }

    bool virtio_gpu_engine::supports(u32 device_feature_bit) const {
        if (!_present || device_feature_bit >= 64)
            return false;

        return (_features & (u64{1} << device_feature_bit)) != 0;
    }

    bool virtio_gpu_engine::query_param(gpu_param param, u64& value) const {
        if (!_present)
            return false;

        switch (param) {
        case gpu_param::command_engine:
            value = 1;

            return true;
        case gpu_param::three_d:
            value = supports(feature_virgl) ? 1 : 0;

            return true;
        case gpu_param::capset_query_fix:
            value = 1;

            return true;
        case gpu_param::resource_blob:
            value = supports(feature_blob) ? 1 : 0;

            return true;
        case gpu_param::host_visible:
            value = _hostmem_length != 0 ? 1 : 0;

            return true;
        case gpu_param::cross_device:
            value = supports(feature_uuid) ? 1 : 0;

            return true;
        case gpu_param::context_init:
            value = supports(feature_ctx_init) ? 1 : 0;

            return true;
        case gpu_param::explicit_debug_name:
            value = supports(feature_ctx_init) ? 1 : 0;

            return true;
        case gpu_param::supported_capsets:
            value = capset_id_mask();

            return true;
        case gpu_param::blob_alignment:
            if (!supports(feature_blob_align))
                return false;

            value = _blob_alignment;

            return true;
        case gpu_param::resource_uuid:
            value = supports(feature_uuid) ? 1 : 0;

            return true;
        case gpu_param::edid:
            value = supports(feature_edid) ? 1 : 0;

            return true;
        }

        return false;
    }

    bool virtio_gpu_engine::capset_info(u32 index, gpu_capset_info& info) const {
        if (index >= _capset_count)
            return false;

        info = _capsets[index];

        return true;
    }

    bool virtio_gpu_engine::capset(u32 id, u32 version, void* data, usz capacity,
                                   usz& size) {
        if (!_present || data == nullptr || capacity == 0)
            return false;

        const gpu_capset_info* found = nullptr;

        for (u32 i = 0; i < _capset_count; ++i) {
            if (_capsets[i].id == id && _capsets[i].max_version >= version) {
                found = &_capsets[i];

                break;
            }
        }

        if (found == nullptr || found->max_size == 0 || found->max_size > 0x30000)
            return false;

        const u32 response_capacity = header_bytes + found->max_size;
        const u32 response_pages    = page_round(response_capacity);
        const u64 response_frame    = astia::mm::kernel_frames().alloc(
            response_pages, astia::mm::frame_flags::zeroed);

        if (response_frame == astia::mm::allocator::invalid_frame)
            return false;

        astia::mm::kernel_mapping response_mapping;

        if (!response_mapping.map(response_frame, response_pages * astia::mm::page_size,
                                  astia::mm::mapping_flags::present |
                                      astia::mm::mapping_flags::writable |
                                      astia::mm::mapping_flags::global |
                                      astia::mm::mapping_flags::no_execute)) {
            astia::mm::kernel_frames().release(response_frame, response_pages);

            return false;
        }

        auto* response = static_cast<u8*>(response_mapping.mapped_address());

        u8 payload[8]{};

        write_u32(payload, 0, found->id);
        write_u32(payload, 4, version);

        u32 response_bytes = 0;

        const command_header header{};

        const bool ok = command(cmd_get_capset, header, payload, sizeof payload, response,
                                response_capacity, response_bytes) &&
                        response_bytes >= header_bytes &&
                        read_u32(response, 0) == resp_ok_capset;

        if (ok) {
            const u32 host_size = found->max_size;
            const u32 available = response_bytes - header_bytes < host_size
                                      ? response_bytes - header_bytes
                                      : host_size;
            const u32 copied =
                available < capacity ? available : static_cast<u32>(capacity);

            copy_bytes(data, response + header_bytes, copied);

            size = copied;
        }

        response_mapping.release();
        astia::mm::kernel_frames().release(response_frame, response_pages);

        return ok;
    }

    u64 virtio_gpu_engine::capset_id_mask() const {
        u64 mask = 0;

        for (u32 i = 0; i < _capset_count; ++i) {
            if (_capsets[i].id < 64)
                mask |= u64{1} << _capsets[i].id;
        }

        return mask;
    }
} // namespace astia::gfx
