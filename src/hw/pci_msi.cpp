#include <astia/arch/interrupts.hpp>
#include <astia/hw/pci.hpp>

namespace astia::hw {
    namespace {
        constexpr u16 msi_control_offset = 0x02;
        constexpr u16 msi_address_low    = 0x04;
        constexpr u16 msi_address_high   = 0x08;
        constexpr u16 msi_data_32        = 0x08;
        constexpr u16 msi_data_64        = 0x0c;
        constexpr u16 msi_mask_32        = 0x0c;
        constexpr u16 msi_mask_64        = 0x10;

        u16 control_offset(const pci_msi_route& route) {
            return static_cast<u16>(route._capability + msi_control_offset);
        }

        u16 data_offset(const pci_msi_route& route) {
            return static_cast<u16>(route._capability +
                                    (route._is_64bit ? msi_data_64 : msi_data_32));
        }

        u16 mask_offset(const pci_msi_route& route) {
            return static_cast<u16>(route._capability +
                                    (route._is_64bit ? msi_mask_64 : msi_mask_32));
        }

        /// Set or clear the single vector's hardware mask bit when the
        /// capability implements per-vector masking.  Returns false only on
        /// a config access failure.
        bool set_vector_masked(pci_msi_route& route, bool masked) {
            if (!route._per_vector_mask)
                return true;

            if (route._device == nullptr || route._capability == 0)
                return false;

            u32 value = 0;

            if (!astia::hw::pci_config_read32(route._device->bdf, mask_offset(route),
                                              value))
                return false;

            const u32 next = masked ? (value | 1u) : (value & ~1u);
            if (next == value)
                return true;

            if (!astia::hw::pci_config_write32(route._device->bdf, mask_offset(route),
                                               next))
                return false;

            asm volatile("" ::: "memory");

            return true;
        }

        void clear_route(pci_msi_route& route) {
            route._device          = nullptr;
            route._vector          = {};
            route._capability      = 0;
            route._is_64bit        = false;
            route._per_vector_mask = false;
            route._registered      = false;
            route._programmed      = false;
            route._vector_masked   = false;
            route._vector_unmasked = false;
            route._disable_pending = false;
            route._enabled         = false;
        }
    } // namespace

    pci_msi_route::~pci_msi_route() {
        release();
    }

    pci_msi_route::pci_msi_route(pci_msi_route&& other) noexcept
        : _device(other._device), _vector(other._vector), _capability(other._capability),
          _is_64bit(other._is_64bit), _per_vector_mask(other._per_vector_mask),
          _registered(other._registered), _programmed(other._programmed),
          _vector_masked(other._vector_masked), _vector_unmasked(other._vector_unmasked),
          _disable_pending(other._disable_pending), _enabled(other._enabled) {
        clear_route(other);
    }

    pci_msi_route& pci_msi_route::operator=(pci_msi_route&& other) noexcept {
        if (this != &other) {
            release();

            _device          = other._device;
            _vector          = other._vector;
            _capability      = other._capability;
            _is_64bit        = other._is_64bit;
            _per_vector_mask = other._per_vector_mask;
            _registered      = other._registered;
            _programmed      = other._programmed;
            _vector_masked   = other._vector_masked;
            _vector_unmasked = other._vector_unmasked;
            _disable_pending = other._disable_pending;
            _enabled         = other._enabled;

            clear_route(other);
        }

        return *this;
    }

    bool pci_msi_route::request(pci_device&                    device,
                                arch::interrupt_vector_handler handler, void* context) {
        const pci_interrupt_info* info = pci_msi_capability(device);

        return info != nullptr && request(device, *info, handler, context);
    }

    bool pci_msi_route::request(pci_device& device, const pci_interrupt_info& capability,
                                arch::interrupt_vector_handler handler, void* context) {
        if (_registered || _vector.valid() || handler == nullptr)
            return false;

        if (!capability.present || capability.msix || capability.vector_count == 0 ||
            capability.capability == 0)
            return false;

        // A malformed descriptor marked invalid by the PCI parser is not
        // routable.  A valid MSI capability remains usable as a fallback even
        // if the primary MSI-X descriptor is invalid or its table unmapped.
        if (&capability == &device.interrupt &&
            device.interrupt_blocker == hw::pci_interrupt_blocker::invalid_capability)
            return false;

        arch::interrupt_vector vector{};

        if (!arch::register_interrupt_vector(handler, context, vector))
            return false;

        _device          = &device;
        _vector          = vector;
        _capability      = capability.capability;
        _is_64bit        = capability.is_64bit;
        _per_vector_mask = capability.per_vector_mask;
        _registered      = true;
        _programmed      = false;
        _vector_masked   = false;
        _vector_unmasked = false;
        _disable_pending = false;
        _enabled         = false;

        arch::msi_message message{};

        if (!arch::interrupt_vector_message(_vector, message)) {
            release();

            return false;
        }

        return true;
    }

    bool pci_msi_route::program() {
        if (!_registered || !_vector.valid() || _device == nullptr || _capability == 0 ||
            !arch::mask_interrupt_vector(_vector))
            return false;

        _vector_masked = true;

        arch::msi_message message{};

        if (!arch::interrupt_vector_message(_vector, message))
            return false;

        if ((message.address_low & 3u) != 0 || (!_is_64bit && message.address_high != 0))
            return false;

        u16 control = 0;

        if (!astia::hw::pci_config_read16(_device->bdf, control_offset(*this), control))
            return false;

        // Disable message generation before changing address/data so a live
        // capability cannot deliver an interrupt to a half-programmed vector.
        if ((control & 1u) != 0) {
            _disable_pending = true;

            if (!astia::hw::pci_config_write16(_device->bdf, control_offset(*this),
                                               static_cast<u16>(control & ~1u)))
                return false;

            _enabled = false;
        }

        if (!astia::hw::pci_config_write32(
                _device->bdf, static_cast<u16>(_capability + msi_address_low),
                message.address_low))
            return false;

        if (_is_64bit &&
            !astia::hw::pci_config_write32(
                _device->bdf, static_cast<u16>(_capability + msi_address_high),
                message.address_high))
            return false;

        if (!astia::hw::pci_config_write16(_device->bdf, data_offset(*this),
                                           static_cast<u16>(message.data & 0xffffu)))
            return false;

        if (!set_vector_masked(*this, true))
            return false;

        asm volatile("" ::: "memory");

        _programmed = true;

        return true;
    }

    bool pci_msi_route::enable() {
        if (!_registered || !_vector.valid() || _device == nullptr || !_programmed ||
            _capability == 0)
            return false;

        u16 control = 0;

        if (!astia::hw::pci_config_read16(_device->bdf, control_offset(*this), control))
            return false;

        // MME=0 selects one message vector; preserve the capability's
        // read-only MMC/64-bit/per-vector-mask bits from the read value.
        const u16 next = static_cast<u16>((control & ~0x0071u) | 1u);

        _disable_pending = true;

        if (!astia::hw::pci_config_write16(_device->bdf, control_offset(*this), next))
            return false;

        _enabled = true;

        return true;
    }

    bool pci_msi_route::unmask() {
        if (!_registered || !_vector.valid() || !_enabled ||
            !arch::unmask_interrupt_vector(_vector))
            return false;

        _vector_unmasked = true;

        if (!set_vector_masked(*this, false)) {
            (void) disable();

            return false;
        }

        return true;
    }

    bool pci_msi_route::disable() {
        bool result = true;

        if (_vector_unmasked && _per_vector_mask) {
            if (!set_vector_masked(*this, true))
                result = false;
        }

        if (_vector_unmasked) {
            if (!arch::mask_interrupt_vector(_vector)) {
                result = false;
            }
            else {
                _vector_unmasked = false;
                _vector_masked   = true;
            }
        }

        if (_disable_pending) {
            if (_device == nullptr || _capability == 0) {
                result = false;
            }
            else {
                u16 control = 0;

                if (!astia::hw::pci_config_read16(_device->bdf, control_offset(*this),
                                                  control) ||
                    !astia::hw::pci_config_write16(_device->bdf, control_offset(*this),
                                                   static_cast<u16>(control & ~1u))) {
                    result = false;
                }
                else {
                    _enabled         = false;
                    _disable_pending = false;
                }
            }
        }

        return result;
    }

    bool pci_msi_route::release() {
        if (!_registered && !_vector.valid())
            return true;

        if (!disable())
            return false;

        if (_registered && !arch::unregister_interrupt_vector(_vector))
            return false;

        clear_route(*this);

        return true;
    }

    bool pci_disable_msi(pci_device& device) {
        const pci_interrupt_info* info = pci_msi_capability(device);

        if (info == nullptr || info->capability == 0)
            return true;

        u16 control = 0;

        return astia::hw::pci_config_read16(
                   device.bdf, static_cast<u16>(info->capability + msi_control_offset),
                   control) &&
               astia::hw::pci_config_write16(
                   device.bdf, static_cast<u16>(info->capability + msi_control_offset),
                   static_cast<u16>(control & ~1u));
    }

    bool pci_restore_msi(pci_device& device, u16 original_control) {
        const pci_interrupt_info* info = pci_msi_capability(device);

        if (info == nullptr || info->capability == 0)
            return true;

        u16 control = 0;

        if (!astia::hw::pci_config_read16(
                device.bdf, static_cast<u16>(info->capability + msi_control_offset),
                control))
            return false;

        control = static_cast<u16>((control & ~0x0071u) | (original_control & 0x0071u));

        return astia::hw::pci_config_write16(
            device.bdf, static_cast<u16>(info->capability + msi_control_offset), control);
    }

    bool pci_msi_request(pci_device* device, arch::interrupt_vector_handler handler,
                         void* context, pci_msi_route* route) {
        return device != nullptr && route != nullptr &&
               route->request(*device, handler, context);
    }

    bool pci_msi_program(pci_msi_route* route) {
        return route != nullptr && route->program();
    }

    bool pci_msi_enable(pci_msi_route* route) {
        return route != nullptr && route->enable();
    }

    bool pci_msi_unmask(pci_msi_route* route) {
        return route != nullptr && route->unmask();
    }

    bool pci_msi_disable(pci_msi_route* route) {
        return route != nullptr && route->disable();
    }

    bool pci_msi_release(pci_msi_route* route) {
        return route != nullptr && route->release();
    }
} // namespace astia::hw
