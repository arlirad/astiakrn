#include <astia/arch/interrupts.hpp>
#include <astia/hw/pci.hpp>

namespace astia::hw {
    namespace {
        volatile u32* table_entry(pci_msix_route& route) {
            if (route._device == nullptr || !route._vector.valid())
                return nullptr;

            pci_device&               device    = *route._device;
            const pci_interrupt_info& interrupt = device.interrupt;

            if (!interrupt.msix || route._table_bar != interrupt.table_bar ||
                route._table_offset != interrupt.table_offset ||
                route._table_index >= interrupt.vector_count ||
                route._table_index >= 2048 || route._table_bar >= device.bar_count)
                return nullptr;

            pci_bar& bar = device.bars[route._table_bar];

            if (!bar.present || route._table_offset > bar.size ||
                16 > bar.size - route._table_offset ||
                route._table_index > (bar.size - route._table_offset - 16) / 16)
                return nullptr;

            const bool mapped_before = bar.mapped_valid;

            if (!mapped_before && !pci_map_bar(device, route._table_bar))
                return nullptr;

            route._mapped_by_route = route._mapped_by_route || !mapped_before;

            const u64 address =
                bar.mapped + route._table_offset + route._table_index * 16;

            return reinterpret_cast<volatile u32*>(address);
        }

        /// True when the route's MSI-X table BAR is still mapped.  A
        /// registry clear may drop the mapping while the IRQ slot keeps the
        /// device alive, and disable() must then not map it again.
        bool table_bar_mapped(const pci_msix_route& route) {
            return route._device != nullptr &&
                   route._table_bar < route._device->bar_count &&
                   route._device->bars[route._table_bar].mapped_valid;
        }

        void mask_table(volatile u32* entry, bool masked) {
            if (entry == nullptr)
                return;

            u32 control = entry[3];

            if (masked)
                control |= 1u;
            else
                control &= ~1u;

            entry[3] = control;

            asm volatile("" ::: "memory");
        }
    } // namespace

    pci_msix_route::~pci_msix_route() {
        release();
    }

    pci_msix_route::pci_msix_route(pci_msix_route&& other) noexcept
        : _device(other._device), _vector(other._vector),
          _table_offset(other._table_offset), _table_index(other._table_index),
          _table_bar(other._table_bar), _mapped_by_route(other._mapped_by_route),
          _registered(other._registered), _vector_masked(other._vector_masked),
          _vector_unmasked(other._vector_unmasked),
          _disable_pending(other._disable_pending), _enabled(other._enabled) {
        other._device          = nullptr;
        other._vector          = {};
        other._table_offset    = 0;
        other._table_index     = 0;
        other._table_bar       = 0;
        other._mapped_by_route = false;
        other._registered      = false;
        other._vector_masked   = false;
        other._vector_unmasked = false;
        other._disable_pending = false;
        other._enabled         = false;
    }

    pci_msix_route& pci_msix_route::operator=(pci_msix_route&& other) noexcept {
        if (this != &other) {
            release();

            _device                = other._device;
            _vector                = other._vector;
            _table_offset          = other._table_offset;
            _table_index           = other._table_index;
            _table_bar             = other._table_bar;
            _mapped_by_route       = other._mapped_by_route;
            _registered            = other._registered;
            _vector_masked         = other._vector_masked;
            _vector_unmasked       = other._vector_unmasked;
            _disable_pending       = other._disable_pending;
            _enabled               = other._enabled;
            other._device          = nullptr;
            other._vector          = {};
            other._table_offset    = 0;
            other._table_index     = 0;
            other._table_bar       = 0;
            other._mapped_by_route = false;
            other._registered      = false;
            other._vector_masked   = false;
            other._vector_unmasked = false;
            other._disable_pending = false;
            other._enabled         = false;
        }

        return *this;
    }

    bool pci_msix_route::request(pci_device&                    device,
                                 arch::interrupt_vector_handler handler, void* context) {
        if (_registered || _vector.valid() || handler == nullptr ||
            !device.interrupt.msix || device.interrupt.vector_count == 0 ||
            device.interrupt_blocker == hw::pci_interrupt_blocker::invalid_capability)
            return false;

        arch::interrupt_vector vector{};

        if (!arch::register_interrupt_vector(handler, context, vector))
            return false;

        _device          = &device;
        _vector          = vector;
        _table_offset    = device.interrupt.table_offset;
        _table_index     = 0;
        _table_bar       = device.interrupt.table_bar;
        _mapped_by_route = false;
        _registered      = true;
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

    bool pci_msix_route::program() {
        if (!_registered || !_vector.valid() || !arch::mask_interrupt_vector(_vector))
            return false;

        _vector_masked = true;

        volatile u32*     entry = table_entry(*this);
        arch::msi_message message{};

        if (entry == nullptr || !arch::interrupt_vector_message(_vector, message))
            return false;

        mask_table(entry, true);

        entry[0] = message.address_low;
        entry[1] = message.address_high;
        entry[2] = message.data;

        asm volatile("" ::: "memory");

        return true;
    }

    bool pci_msix_route::enable() {
        if (!_registered || !_vector.valid() || _device == nullptr)
            return false;

        volatile u32* entry = table_entry(*this);

        u16 control = 0;

        if (entry == nullptr ||
            !pci_config_read16(_device->bdf,
                               static_cast<u16>(_device->interrupt.capability + 2),
                               control))
            return false;

        _disable_pending = true;

        if (!pci_config_write16(_device->bdf,
                                static_cast<u16>(_device->interrupt.capability + 2),
                                static_cast<u16>((control | (1u << 15)) & ~(1u << 14))))
            return false;

        _enabled = true;

        return true;
    }

    bool pci_msix_route::unmask() {
        if (!_registered || !_vector.valid() || !_enabled ||
            !arch::unmask_interrupt_vector(_vector))
            return false;

        _vector_unmasked = true;

        volatile u32* entry = table_entry(*this);
        if (entry == nullptr) {
            (void) disable();

            return false;
        }

        mask_table(entry, false);

        return true;
    }

    bool pci_msix_route::disable() {
        bool result = true;

        if (_vector_unmasked) {
            if (!arch::mask_interrupt_vector(_vector)) {
                result = false;
            }
            else {
                _vector_unmasked = false;
                _vector_masked   = true;
            }

            // Skip the table when its BAR is already unmapped: the global
            // MSI-X enable below still stops the vector, and mapping it
            // again would resurrect a torn-down device window.
            if (table_bar_mapped(*this)) {
                volatile u32* entry = table_entry(*this);
                if (entry == nullptr)
                    result = false;
                else
                    mask_table(entry, true);
            }
        }

        if (_disable_pending) {
            if (_device == nullptr) {
                result = false;
            }
            else {
                u16 control = 0;

                if (!pci_config_read16(
                        _device->bdf, static_cast<u16>(_device->interrupt.capability + 2),
                        control) ||
                    !pci_config_write16(
                        _device->bdf, static_cast<u16>(_device->interrupt.capability + 2),
                        static_cast<u16>(control & ~(1u << 15)))) {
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

    bool pci_msix_route::release() {
        if (!_registered && !_vector.valid())
            return true;

        if (!disable())
            return false;

        if (_device != nullptr && _mapped_by_route) {
            // The registry may have dropped the mapping already; only
            // unmap what this route still owns.
            if (_table_bar < _device->bar_count &&
                _device->bars[_table_bar].mapped_valid &&
                !pci_unmap_bar(*_device, _table_bar))
                return false;

            _mapped_by_route = false;
        }

        if (_registered && !arch::unregister_interrupt_vector(_vector))
            return false;

        _device          = nullptr;
        _vector          = {};
        _table_offset    = 0;
        _table_index     = 0;
        _table_bar       = 0;
        _mapped_by_route = false;
        _registered      = false;
        _vector_masked   = false;
        _vector_unmasked = false;
        _disable_pending = false;
        _enabled         = false;

        return true;
    }

    bool pci_disable_msix(pci_device& device) {
        if (!device.interrupt.msix)
            return true;

        u16 control = 0;

        return pci_config_read16(device.bdf,
                                 static_cast<u16>(device.interrupt.capability + 2),
                                 control) &&
               pci_config_write16(device.bdf,
                                  static_cast<u16>(device.interrupt.capability + 2),
                                  static_cast<u16>((control | (1u << 14)) & ~(1u << 15)));
    }

    bool pci_restore_msix(pci_device& device, u16 original_control) {
        if (!device.interrupt.msix)
            return true;

        u16 control = 0;

        if (!pci_config_read16(
                device.bdf, static_cast<u16>(device.interrupt.capability + 2), control))
            return false;

        control = static_cast<u16>((control & ~0xc000u) | (original_control & 0xc000u));

        return pci_config_write16(
            device.bdf, static_cast<u16>(device.interrupt.capability + 2), control);
    }

    u64 pci_bar_mapped(const pci_device& device, u8 index) {
        return index < device.bar_count ? device.bars[index].mapped : 0;
    }

    u64 pci_bar_size(const pci_device& device, u8 index) {
        return index < device.bar_count ? device.bars[index].size : 0;
    }

    u32 pci_read32(const pci_device& device, u16 offset) {
        u32 value = ~u32{0};

        return pci_config_read32(device.bdf, offset, value) ? value : ~u32{0};
    }

    u16 pci_read16(const pci_device& device, u16 offset) {
        u16 value = ~u16{0};

        return pci_config_read16(device.bdf, offset, value) ? value : ~u16{0};
    }

    bool pci_write16(const pci_device& device, u16 offset, u16 value) {
        return pci_config_write16(device.bdf, offset, value);
    }

    bool pci_msix_request(pci_device* device, arch::interrupt_vector_handler handler,
                          void* context, pci_msix_route* route) {
        return device != nullptr && route != nullptr &&
               route->request(*device, handler, context);
    }

    bool pci_msix_program(pci_msix_route* route) {
        return route != nullptr && route->program();
    }

    bool pci_msix_enable(pci_msix_route* route) {
        return route != nullptr && route->enable();
    }

    bool pci_msix_unmask(pci_msix_route* route) {
        return route != nullptr && route->unmask();
    }

    bool pci_msix_disable(pci_msix_route* route) {
        return route != nullptr && route->disable();
    }

    bool pci_msix_release(pci_msix_route* route) {
        return route != nullptr && route->release();
    }
} // namespace astia::hw
