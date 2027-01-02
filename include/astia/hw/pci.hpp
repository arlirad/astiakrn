#pragma once

#include <astia/arch/interrupts.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/mmio.hpp>
#include <astia/optional.hpp>
#include <astia/resource_limits.hpp>

namespace astia::hw {
    using pci_bdf = arch::pci_bdf;

    using pci_config_read_fn  = u32 (*)(pci_bdf, u16);
    using pci_config_write_fn = void (*)(pci_bdf, u16, u32);

    struct pci_config_backend {
        pci_config_read_fn  read  = nullptr;
        pci_config_write_fn write = nullptr;
    };

    bool pci_set_config_backend(pci_config_backend backend);
    void pci_reset_config_backend();

    bool pci_config_read32(pci_bdf address, u16 offset, u32& value);
    bool pci_config_read16(pci_bdf address, u16 offset, u16& value);
    bool pci_config_read8(pci_bdf address, u16 offset, u8& value);
    bool pci_config_write32(pci_bdf address, u16 offset, u32 value);
    bool pci_config_write16(pci_bdf address, u16 offset, u16 value);
    bool pci_config_write8(pci_bdf address, u16 offset, u8 value);

    enum class pci_bar_kind : u8 { memory, io };

    struct pci_bar {
        u64          address      = 0;
        u64          size         = 0;
        u64          mapped       = 0;
        pci_bar_kind kind         = pci_bar_kind::memory;
        bool         io           = false;
        bool         prefetchable = false;
        bool         is_64bit     = false;
        bool         present      = false;
        bool         probe_failed = false;
        bool         mapped_valid = false;
        u8           address_bits = 0;
        u8           index        = 0;

        /// Map through the fail-closed arch PCI mapper and return an owning
        /// mapping; release through the matching PCI unmap path.
        optional<hw::mmio_mapping> map() const;
    };

    struct pci_capability {
        u8 id     = 0;
        u8 offset = 0;
        u8 next   = 0;
    };

    struct pci_extended_capability {
        u16 id      = 0;
        u16 version = 0;
        u16 offset  = 0;
        u16 next    = 0;
    };

    struct pci_interrupt_info {
        bool present         = false;
        bool enabled         = false;
        bool msix            = false;
        bool is_64bit        = false;
        bool per_vector_mask = false;
        u16  vector_count    = 0;
        u16  vector_capable  = 0;
        u8   capability      = 0;
        u8   table_bar       = 0;
        u8   pba_bar         = 0;
        u32  table_offset    = 0;
        u32  pba_offset      = 0;
    };

    enum class pci_interrupt_capability : u8 { none, msi, msix };

    enum class pci_interrupt_blocker : u8 {
        none,
        no_capability,
        no_vector_router,
        msix_table_unmapped,
        invalid_capability,
    };

    struct pci_device {
        pci_bdf        bdf{};
        u8             bus                   = 0;
        u8             device                = 0;
        u8             function              = 0;
        u16            vendor_id             = 0;
        u16            device_id             = 0;
        u16            command               = 0;
        u16            status                = 0;
        u8             revision              = 0;
        u8             class_code            = 0;
        u8             subclass              = 0;
        u8             programming_interface = 0;
        u8             header_type           = 0;
        u8             interrupt_line        = 0xff;
        u8             interrupt_pin         = 0;
        u8             bar_count             = 0;
        u8             capability_count      = 0;
        u8             extended_count        = 0;
        bool           bus_master_enabled    = false;
        bool           memory_enabled        = false;
        pci_bar        bars[resource_limits::abi::pci_bar_count]{};
        pci_capability capabilities[resource_limits::abi::pci_capability_count]{};
        pci_extended_capability
            extended_capabilities[resource_limits::abi::pci_extended_capability_count]{};
        pci_interrupt_info    interrupt{};
        pci_interrupt_blocker interrupt_blocker = pci_interrupt_blocker::no_capability;
    };

    class pci_device_info final : public hw::device {
        public:
        explicit pci_device_info(const pci_device& value);
        pci_device_info(const pci_device& value, const pci_interrupt_info& msi_interrupt);

        pci_device_info(const pci_device_info&)            = delete;
        pci_device_info& operator=(const pci_device_info&) = delete;

        hw::bus_kind bus() const override {
            return hw::bus_kind::pci;
        }

        const void* type_tag() const override {
            return tag();
        }

        bool equals(const hw::device_info& other) const override;
        void describe(hw::device_attribute_sink& sink) const override;

        const pci_device& device() const {
            return value_;
        }

        pci_device& mutable_device() const {
            return value_;
        }

        /// Opaque per-driver state for this function.  The driver owns what
        /// it stores here and clears it when the device is released.
        void* driver_data() const {
            return _driver_data;
        }

        void set_driver_data(void* value) const {
            _driver_data = value;
        }

        /// MSI capability information kept even when MSI-X is the preferred
        /// primary capability in `device().interrupt`, so a failed MSI-X route
        /// can fall back to MSI on the same function.
        const pci_interrupt_info& msi_interrupt() const {
            return _msi_interrupt;
        }

        static const pci_device_info* get(const hw::device_info& value);

        static const void* tag() {
            static const u8 value = 0;

            return &value;
        }

        private:
        mutable pci_device         value_;
        mutable void*              _driver_data = nullptr;
        mutable pci_interrupt_info _msi_interrupt{};
    };

    /// The function's MSI capability, independent of whether MSI-X is also
    /// present.  Manually constructed test devices that only fill in
    /// `interrupt` are accepted when that descriptor itself describes MSI.
    inline const pci_interrupt_info* pci_msi_capability(const pci_device& device) {
        if (device.interrupt.present && !device.interrupt.msix)
            return &device.interrupt;

        return nullptr;
    }

    inline const pci_interrupt_info* pci_msi_capability(const pci_device_info& device) {
        if (device.msi_interrupt().present)
            return &device.msi_interrupt();

        return pci_msi_capability(device.device());
    }

    class pci_registry {
        public:
        static constexpr u32 max_devices = resource_limits::policy::pci_devices;

        void clear();

        /// Add one function.  The registry owns the node; the caller may keep
        /// a shared reference and attach it to a bus.
        mm::shptr<pci_device_info> add_shared(const pci_device& value);
        mm::shptr<pci_device_info> add_shared(const pci_device&         value,
                                              const pci_interrupt_info& msi_interrupt);

        /// Convenience raw pointer for tests that only inspect the registry.
        pci_device_info* add(const pci_device& value);

        pci_device*       find(pci_bdf address);
        const pci_device* find(pci_bdf address) const;

        u32 count() const;

        pci_device_info*       at_info(u32 index);
        const pci_device_info* at_info(u32 index) const;

        /// Shared reference to one slot, so a holder can keep a device
        /// alive across clear() (the IRQ slot table does).
        mm::shptr<pci_device_info> shared_at(u32 index);

        pci_device*       at(u32 index);
        const pci_device* at(u32 index) const;

        private:
        /// Serialises the slot table: enumeration adds, drivers look up.
        /// Only process context touches it, and no method holds it across
        /// the device teardown in clear() (which takes the PCI state lock).
        mutable core::spinlock     _lock{};
        mm::shptr<pci_device_info> devices_[max_devices]{};
    };

    using pci_filter_fn = bool (*)(const pci_device&);

    /// One host-bridge memory window BARs may be assigned from. `limit` is
    /// exclusive. 32-bit BARs only use non-64-bit windows; a 64-bit BAR
    /// prefers a 64-bit window and falls back to a 32-bit one when it fits.
    struct pci_bar_window {
        u64  base     = 0;
        u64  limit    = 0;
        bool is_64bit = false;
    };

    /// Advertise a memory window for BAR assignment during enumeration.
    /// A window needs a nonzero base below its exclusive limit; an exact
    /// duplicate is kept once. Returns false for an invalid window or a
    /// full table (`resource_limits::policy::pci_windows`).
    bool pci_add_bar_window(const pci_bar_window& window);

    /// Drop every advertised window. Assignment then leaves BARs untouched,
    /// which is the behavior platforms without a PCI memory window had.
    void pci_reset_bar_windows();

    core::task<u32> pci_enumerate(pci_filter_fn filter = nullptr);
    bool            pci_probe_bar(pci_device& device, u8 index);
    /// Enable memory-space decoding so the device's MMIO BARs respond.
    /// Firmware only leaves it on for devices it drove itself.
    bool pci_enable_memory(pci_device& device);
    bool pci_enable_bus_master(pci_device& device);
    bool pci_disable_bus_master(pci_device& device);

    inline bool pci_enable_bus_master(pci_device* device) {
        return device != nullptr && pci_enable_bus_master(*device);
    }

    inline bool pci_disable_bus_master(pci_device* device) {
        return device != nullptr && pci_disable_bus_master(*device);
    }

    bool                     pci_refresh_capabilities(pci_device& device);
    pci_interrupt_capability pci_interrupt_capability_of(const pci_device& device);
    pci_interrupt_blocker    pci_interrupt_status(const pci_device& device);

    using pci_mmio_map_fn   = bool (*)(u64 physical, u64 size, bool prefetchable,
                                     arch::pci_mmio_mapping& mapping);
    using pci_mmio_unmap_fn = void (*)(u64 virtual_address, u64 size);
    /// Reject a programmed BAR address the platform cannot route (outside
    /// its MMIO window, aliasing ECAM or another reserved device window).
    using pci_bar_validate_fn = bool (*)(u64 address, u64 size);

    bool pci_set_bar_validator(pci_bar_validate_fn validate);
    bool pci_set_mmio_mapper(pci_mmio_map_fn map, pci_mmio_unmap_fn unmap);

    /// Translate a CPU physical DMA buffer into the address the device emits
    /// on the bus.  Platforms with an IOMMU register a mapper (the ppc64 TCE
    /// window does at boot); without one the bus address is the physical
    /// address, which is what non-IOMMU platforms need.
    using pci_dma_map_fn   = bool (*)(u64 physical, u64 size, u64& bus_address);
    using pci_dma_unmap_fn = void (*)(u64 bus_address, u64 size);

    bool pci_set_dma_mapper(pci_dma_map_fn map, pci_dma_unmap_fn unmap);
    bool pci_dma_map(u64 physical, u64 size, u64& bus_address);
    void pci_dma_unmap(u64 bus_address, u64 size);

    bool pci_map_bar(pci_device& device, u8 index);
    bool pci_unmap_bar(pci_device& device, u8 index);

    inline bool pci_map_bar(pci_device* device, u8 index) {
        return device != nullptr && pci_map_bar(*device, index);
    }

    inline bool pci_unmap_bar(pci_device* device, u8 index) {
        return device != nullptr && pci_unmap_bar(*device, index);
    }

    class pci_msix_route final {
        public:
        pci_msix_route() = default;
        ~pci_msix_route();
        pci_msix_route(const pci_msix_route&)            = delete;
        pci_msix_route& operator=(const pci_msix_route&) = delete;
        pci_msix_route(pci_msix_route&& other) noexcept;
        pci_msix_route& operator=(pci_msix_route&& other) noexcept;

        bool request(pci_device& device, arch::interrupt_vector_handler handler,
                     void* context);
        bool program();
        bool enable();
        bool unmask();
        bool disable();
        bool release();

        bool active() const {
            return _vector.valid();
        }

        u32 table_index() const {
            return _table_index;
        }

        bool registered() const {
            return _registered;
        }

        public:
        pci_device*            _device = nullptr;
        arch::interrupt_vector _vector{};
        u32                    _table_offset    = 0;
        u32                    _table_index     = 0;
        u8                     _table_bar       = 0;
        bool                   _mapped_by_route = false;
        bool                   _registered      = false;
        bool                   _vector_masked   = false;
        bool                   _vector_unmasked = false;
        bool                   _disable_pending = false;
        bool                   _enabled         = false;
    };

    class pci_msi_route final {
        public:
        pci_msi_route() = default;
        ~pci_msi_route();
        pci_msi_route(const pci_msi_route&)            = delete;
        pci_msi_route& operator=(const pci_msi_route&) = delete;
        pci_msi_route(pci_msi_route&& other) noexcept;
        pci_msi_route& operator=(pci_msi_route&& other) noexcept;

        bool request(pci_device& device, arch::interrupt_vector_handler handler,
                     void* context);
        bool request(pci_device& device, const pci_interrupt_info& msi_capability,
                     arch::interrupt_vector_handler handler, void* context);
        bool program();
        bool enable();
        bool unmask();
        bool disable();
        bool release();

        bool active() const {
            return _vector.valid();
        }

        bool registered() const {
            return _registered;
        }

        bool programmed() const {
            return _programmed;
        }

        bool enabled() const {
            return _enabled;
        }

        public:
        pci_device*            _device = nullptr;
        arch::interrupt_vector _vector{};
        u8                     _capability      = 0;
        bool                   _is_64bit        = false;
        bool                   _per_vector_mask = false;
        bool                   _registered      = false;
        bool                   _programmed      = false;
        bool                   _vector_masked   = false;
        bool                   _vector_unmasked = false;
        bool                   _disable_pending = false;
        bool                   _enabled         = false;
    };

    bool pci_disable_msix(pci_device& device);

    inline bool pci_disable_msix(pci_device* device) {
        return device != nullptr && pci_disable_msix(*device);
    }

    bool pci_restore_msix(pci_device& device, u16 original_control);

    inline bool pci_restore_msix(pci_device* device, u16 original_control) {
        return device != nullptr && pci_restore_msix(*device, original_control);
    }

    bool pci_disable_msi(pci_device& device);

    inline bool pci_disable_msi(pci_device* device) {
        return device != nullptr && pci_disable_msi(*device);
    }

    bool pci_restore_msi(pci_device& device, u16 original_control);

    inline bool pci_restore_msi(pci_device* device, u16 original_control) {
        return device != nullptr && pci_restore_msi(*device, original_control);
    }

    u64 pci_bar_mapped(const pci_device& device, u8 index);

    inline u64 pci_bar_mapped(const pci_device* device, u8 index) {
        return device == nullptr ? 0 : pci_bar_mapped(*device, index);
    }

    u64 pci_bar_size(const pci_device& device, u8 index);

    inline u64 pci_bar_size(const pci_device* device, u8 index) {
        return device == nullptr ? 0 : pci_bar_size(*device, index);
    }

    /// Move-only owner of one mapped PCI BAR. A refused unmap keeps ownership
    /// so the caller can retry; destruction attempts the release again.
    class pci_mmio_region final {
        public:
        pci_mmio_region() = default;

        ~pci_mmio_region() {
            (void) release();
        }

        pci_mmio_region(const pci_mmio_region&)            = delete;
        pci_mmio_region& operator=(const pci_mmio_region&) = delete;

        pci_mmio_region(pci_mmio_region&& other) noexcept
            : _device(other._device), _index(other._index), _base(other._base),
              _length(other._length), _owned(other._owned) {
            other.clear();
        }

        pci_mmio_region& operator=(pci_mmio_region&& other) noexcept {
            if (this != &other) {
                (void) release();

                _device = other._device;
                _index  = other._index;
                _base   = other._base;
                _length = other._length;
                _owned  = other._owned;

                other.clear();
            }

            return *this;
        }

        bool acquire(pci_device& device, u8 index) {
            if (_owned || !pci_map_bar(device, index))
                return false;

            _device = &device;
            _index  = index;
            _base   = pci_bar_mapped(device, index);
            _length = pci_bar_size(device, index);
            _owned  = true;

            return true;
        }

        bool release() {
            if (!_owned)
                return true;

            if (!pci_unmap_bar(*_device, _index))
                return false;

            clear();

            return true;
        }

        /// Relinquish ownership without unmapping. Used when a device must
        /// stay quarantined with its BAR still mapped until reboot.
        void detach_without_release() {
            clear();
        }

        bool valid() const {
            return _owned;
        }

        explicit operator bool() const {
            return _owned;
        }

        u64 base() const {
            return _owned ? _base : 0;
        }

        u64 length() const {
            return _owned ? _length : 0;
        }

        u8 index() const {
            return _owned ? _index : 0;
        }

        private:
        void clear() {
            _device = nullptr;
            _index  = 0;
            _base   = 0;
            _length = 0;
            _owned  = false;
        }

        pci_device* _device = nullptr;
        u8          _index  = 0;
        u64         _base   = 0;
        u64         _length = 0;
        bool        _owned  = false;
    };

    /// Acquire a BAR for the duration of `body` and release it even when the
    /// body fails. Returns true only when the body succeeded and the release
    /// was accepted.
    template <typename Body>
    bool with_mapped_bar(pci_device& device, u8 index, Body&& body) {
        pci_mmio_region region;

        if (!region.acquire(device, index))
            return false;

        const bool result = body(region);

        return region.release() && result;
    }

    u32 pci_read32(const pci_device& device, u16 offset);

    inline u32 pci_read32(const pci_device* device, u16 offset) {
        return device == nullptr ? ~u32{0} : pci_read32(*device, offset);
    }

    u16 pci_read16(const pci_device& device, u16 offset);

    inline u16 pci_read16(const pci_device* device, u16 offset) {
        return device == nullptr ? ~u16{0} : pci_read16(*device, offset);
    }

    bool pci_write16(const pci_device& device, u16 offset, u16 value);

    inline bool pci_write16(const pci_device* device, u16 offset, u16 value) {
        return device != nullptr && pci_write16(*device, offset, value);
    }

    bool pci_msix_request(pci_device* device, arch::interrupt_vector_handler handler,
                          void* context, pci_msix_route* route);
    bool pci_msix_program(pci_msix_route* route);
    bool pci_msix_enable(pci_msix_route* route);
    bool pci_msix_unmask(pci_msix_route* route);
    bool pci_msix_disable(pci_msix_route* route);
    bool pci_msix_release(pci_msix_route* route);

    bool pci_msi_request(pci_device* device, arch::interrupt_vector_handler handler,
                         void* context, pci_msi_route* route);
    bool pci_msi_program(pci_msi_route* route);
    bool pci_msi_enable(pci_msi_route* route);
    bool pci_msi_unmask(pci_msi_route* route);
    bool pci_msi_disable(pci_msi_route* route);
    bool pci_msi_release(pci_msi_route* route);
} // namespace astia::hw
