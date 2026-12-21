#pragma once

#include <astia/common.hpp>
#include <astia/core/task.hpp>
#include <astia/hw/bus.hpp>
#include <astia/hw/device.hpp>
#include <astia/mm/shptr.hpp>

// Platform (device-tree) bus: the devices that have no discoverable bus of
// their own, described by firmware instead of a probe.  The device info
// mirrors pci_device_info: one node per device-tree node, carrying a bounded
// copy of the identity a driver matches on.
namespace astia::hw {
    /// One `reg` entry of a platform device: an MMIO (or port) window.
    struct platform_range {
        u64 base = 0;
        u64 size = 0;
    };

    /// Bounded description of one device-tree node.  Everything is copied:
    /// the flattened tree only lives during the walk that produced it.
    struct platform_device {
        static constexpr usz max_path       = 128;
        static constexpr usz max_compatible = 64;
        static constexpr u32 max_ranges     = 4;

        char           path[max_path]{};
        char           name[node::max_name]{};
        char           compatible[max_compatible]{};
        platform_range ranges[max_ranges]{};
        u32            range_count   = 0;
        u32            interrupt     = 0;
        bool           has_interrupt = false;
    };

    class platform_device_info final : public hw::device {
        public:
        explicit platform_device_info(const platform_device& value);

        platform_device_info(const platform_device_info&)            = delete;
        platform_device_info& operator=(const platform_device_info&) = delete;

        hw::bus_kind bus() const override {
            return hw::bus_kind::platform;
        }

        const void* type_tag() const override;

        bool equals(const hw::device_info& other) const override;
        void describe(hw::device_attribute_sink& sink) const override;

        const platform_device& device() const;

        const char* path() const;
        const char* compatible() const;
        bool        compatible_is(const char* text) const;

        u32            range_count() const;
        platform_range range(u32 index) const;

        u32  interrupt() const;
        bool has_interrupt() const;

        static const platform_device_info* get(const hw::device_info& value);

        static const void* tag();

        private:
        platform_device value_;
    };

    /// Registry of the platform devices the last enumeration created.  It
    /// owns the nodes; the platform bus holds a child reference to each.
    class platform_registry {
        public:
        static constexpr u32 max_devices = node::max_children;

        /// Detach every device from the bus and drop the registry's
        /// reference.  A device a driver still has bound stays alive
        /// through the binding.
        void clear();

        mm::shptr<platform_device_info> add_shared(const platform_device& value);
        platform_device_info*           add(const platform_device& value);

        u32 count() const;

        platform_device_info*       at_info(u32 index);
        const platform_device_info* at_info(u32 index) const;

        /// Shared reference to one registry entry, for callers that must hand
        /// ownership to the driver registry without taking the node away
        /// from the platform bus.
        mm::shptr<platform_device_info> at_shared(u32 index) const;

        private:
        mm::shptr<platform_device_info> devices_[max_devices]{};
    };

    platform_registry& platform_devices();

    /// The platform bus node ("platform"), a child of the core bus.
    bus& platform_bus();

    /// Create one platform device, attach it to the platform bus and try to
    /// bind a driver to it.  The board-table fallback uses this when the
    /// firmware handed over no device tree.
    core::task<bool> platform_add(const platform_device& value);

    /// Walk an untrusted flattened device tree and publish the devices whose
    /// `compatible` is in the platform whitelist.  Interrupt lines are
    /// resolved through `interrupt-parent` against the INTC nodes found in
    /// the same tree (the A10 INTC has `#interrupt-cells = <1>`).
    ///
    /// A null blob (no FDT handoff) clears the registry and publishes
    /// nothing.  Returns the number of devices created.
    core::task<u32> platform_enumerate(const u8* blob, u32 window_size);
} // namespace astia::hw
