#pragma once

#include <astia/common.hpp>
#include <astia/gfx/device.hpp>
#include <astia/hw/mmio.hpp>
#include <astia/hw/pci.hpp>
#include <astia/mm/kernel_mapping.hpp>

namespace astia::gfx {
    /// Modern virtio-gpu transport: PCI capability discovery, feature
    /// negotiation and a polling control queue.  Display stays on the boot
    /// framebuffer; this engine supplies GPU identity, capabilities,
    /// objects, contexts, command submission and fences to the DRM front end.
    class virtio_gpu_engine final {
        public:
        bool initialize(hw::pci_bdf address);

        bool present() const {
            return _present;
        }

        u16 vendor_id() const {
            return _vendor;
        }

        u16 device_id() const {
            return _device;
        }

        bool supports(u32 device_feature_bit) const;

        bool query_param(gpu_param param, u64& value) const;

        u32 capset_count() const {
            return _capset_count;
        }

        bool capset_info(u32 index, gpu_capset_info& info) const;
        bool capset(u32 id, u32 version, void* data, usz capacity, usz& size);
        u64  capset_id_mask() const;

        bool create_object(const gpu_object_desc& desc, gpu_object_info& info);
        void destroy_object(u32 handle);
        mm::phys_region* object_region(u32 handle);

        u32  create_context(const gpu_context_desc& desc);
        void destroy_context(u32 context);

        bool submit(const gpu_submit& submit, u32& fence);
        bool fence_signaled(u32 fence) const;
        void destroy_fence(u32 fence);

        private:
        struct region {
            hw::mmio_mapping mapping{};
            u32              length = 0;
        };

        struct command_header {
            u32 flags    = 0;
            u64 fence_id = 0;
            u32 ctx_id   = 0;
            u8  ring_idx = 0;
        };

        struct object_slot {
            bool             used           = false;
            u32              handle         = 0;
            u32              resource_id    = 0;
            u32              context        = 0;
            mm::phys_region* region         = nullptr;
            u64              hostmem_offset = 0;
            u64              hostmem_size   = 0;
            bool             hostmem_mapped = false;
        };

        struct fence_slot {
            bool used     = false;
            bool signaled = false;
            u64  id       = 0;
        };

        bool map_capabilities();
        bool read_bar(u8 index, u64& base) const;
        bool configure_control_queue();
        bool read_device_config();
        bool enumerate_capsets();
        bool command(u32 type, const command_header& header, const void* part1,
                     u32 part1_bytes, const void* part2, u32 part2_bytes, void* response,
                     u32 response_capacity, u32& response_bytes);
        bool command(u32 type, const command_header& header, const void* payload,
                     u32 payload_bytes, void* response, u32 response_capacity,
                     u32& response_bytes);
        bool expect_nodata(u32 type, const command_header& header, const void* part1,
                           u32 part1_bytes, const void* part2, u32 part2_bytes);
        bool allocate_hostmem(u64 size, u64& offset) const;
        u32  allocate_resource_id();

        hw::pci_bdf _address{};
        u16         _vendor   = 0;
        u16         _device   = 0;
        u64         _features = 0;
        region      _common{};
        region      _notify{};
        region      _device_cfg{};
        u32         _notify_multiplier = 0;
        u64         _notify_offset     = 0;
        u32         _num_scanouts      = 0;
        u32         _num_capsets       = 0;
        u32         _blob_alignment    = 0;
        u64         _hostmem_physical  = 0;
        u64         _hostmem_length    = 0;

        u64                _queue_frame = 0;
        mm::kernel_mapping _queue_mapping;
        u8*                _queue_memory = nullptr;
        u16                _queue_size   = 0;
        u16                _avail_index  = 0;
        u16                _used_index   = 0;
        bool               _present      = false;

        static constexpr u32 max_capsets = 8;
        static constexpr u32 max_objects = 256;
        static constexpr u32 max_fences  = 256;

        gpu_capset_info _capsets[max_capsets]{};
        u32             _capset_count = 0;

        object_slot _objects[max_objects]{};
        fence_slot  _fences[max_fences]{};
        u32         _next_resource_id = 1;
        u32         _next_context_id  = 1;
        u64         _next_fence_id    = 1;
    };
} // namespace astia::gfx
