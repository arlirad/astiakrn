#include <astia/acpi.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/pci_intx.hpp>
#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/dev/pci_irq.hpp>
#include <astia/hw/pci.hpp>

void* operator new(astia::usz size, void* where) noexcept;

namespace astia::dev {
    namespace {
        struct irq_slot {
            alignas(pci_irq) u8 storage[sizeof(pci_irq)];
            bool used = false;

            pci_irq* value() {
                return reinterpret_cast<pci_irq*>(storage);
            }
        };

        irq_slot* slots() {
            // Keep first use in process context; IRQs only use published slots.
            // A slot is keyed by the registry index, so a re-enumeration can
            // hand the same index to a different device: pci_irq_for rebinds
            // (or refuses) a stale slot before returning it.
            static irq_slot value[astia::hw::pci_registry::max_devices]{};

            return value;
        }

        /// Serialises the slot table.  Only process context claims slots;
        /// dispatch reaches an already published pci_irq through its callback
        /// context, never through this table.
        core::spinlock slots_lock;
    } // namespace

    pci_irq::~pci_irq() {
        (void) release_source();
    }

    void pci_irq::dispatch() {
        if (!_active)
            return;

        // Prototype: the list changes only from teardown, which the arch
        // in-flight refusal keeps off this window for the last listener.
        for (u32 index = 0; index < _listener_count; ++index) {
            if (_listeners[index] != nullptr)
                _listeners[index]->irq();
        }
    }

    void pci_irq::legacy_entry(void* context) {
        auto* self = static_cast<pci_irq*>(context);
        if (self != nullptr)
            self->dispatch();
    }

    void pci_irq::vector_entry(void* context) {
        auto* self = static_cast<pci_irq*>(context);
        if (self != nullptr)
            self->dispatch();
    }

    void pci_irq::poll_entry(void* context) {
        auto* self = static_cast<pci_irq*>(context);
        if (self != nullptr)
            self->dispatch();
    }

    bool pci_irq::attach(irqable& listener) {
        if (_device == nullptr || _listener_count == max_listeners)
            return false;

        for (u32 index = 0; index < _listener_count; ++index) {
            if (_listeners[index] == &listener)
                return false;
        }

        const bool first = _listener_count == 0;

        if (first && !claim_source())
            return false;

        _listeners[_listener_count++] = &listener;

        // All-or-nothing: the listener is linked before the gate opens (so
        // the interrupt finds it), and a refused unmask unwinds the attach.
        if (!unmask()) {
            _listeners[--_listener_count] = nullptr;

            if (first)
                (void) release_source();

            return false;
        }

        return true;
    }

    bool pci_irq::detach(irqable& listener) {
        u32 index = 0;

        while (index < _listener_count && _listeners[index] != &listener) {
            ++index;
        }

        if (index == _listener_count)
            return false;

        // The last listener releases the source; a refused release (dispatch
        // in flight) keeps the listener so teardown can retry.
        if (_listener_count == 1 && !release_source())
            return false;

        for (u32 next = index + 1; next < _listener_count; ++next) {
            _listeners[next - 1] = _listeners[next];
        }

        _listeners[--_listener_count] = nullptr;

        return true;
    }

    bool pci_irq::claim_source() {
        const bool legacy = claim_legacy();

        if (legacy || (!_prefer_polled && claim_msix())) {
            _active = true;

            return true;
        }

        // No hardware source: the platform (not the device) is at fault, so
        // fall back to the timer-backed source and keep the listener list.
        _polled.configure(&pci_irq::poll_entry, this);

        _polled_mode = true;
        _active      = true;

        return true;
    }

    bool pci_irq::claim_legacy() {
        if (_device == nullptr || _device->interrupt_pin == 0)
            return false;

        u8   line            = _device->interrupt_line;
        u8   gsi             = 0;
        u32  intid           = 0;
        u32  trigger         = 0;
        bool platform_routed = false;

        if (astia::acpi::rsdp() != 0) {
            if (line == 0 || line == 0xff) {
                astia::acpi::pci_route route{};

                if (!astia::acpi::resolve_pci_route(_device->bus, _device->device,
                                                    _device->function,
                                                    _device->interrupt_pin, route))
                    return false;

                line = route.irq;
                gsi  = route.gsi;
            }
            else {
                if (line > 15)
                    return false;

                gsi = astia::acpi::gsi_for_irq(line);
            }

            if (line > 15)
                return false;
        }
        else if (astia::arch::resolve_pci_intx(_device->bus, _device->device,
                                               _device->function, _device->interrupt_pin,
                                               line, intid, trigger)) {
            // Device-tree routed INTx: the platform line is not a PIC line, so
            // it may exceed 15 and the controller number is a GIC INTID.
            platform_routed = true;
        }
        else {
            return false;
        }

        _callback.handler = &pci_irq::legacy_entry;
        _callback.context = this;

        if (!astia::arch::register_irq_callback(line, _callback))
            return false;

        _line   = line;
        _legacy = true;

        const u16 command = astia::hw::pci_read16(*_device, 0x04);

        (void) astia::hw::pci_write16(*_device, 0x04,
                                      static_cast<u16>(command & ~(1u << 10)));

        const bool routed =
            platform_routed
                ? astia::arch::route_pci_intx(line, intid, trigger)
                : astia::arch::route_gsi(line, astia::acpi::ioapic_base(), gsi);
        if (!routed) {
            // Unregister refuses a live line: mask it first (no route means
            // no interrupt is delivered), then drain a dispatch that raced
            // the mask so the callback node cannot stay linked to this
            // object.  release_source() retries if the drain gives up.
            (void) astia::arch::mask_irq_handler(line);

            bool removed = astia::arch::unregister_irq_callback(line, _callback);

            for (unsigned spin = 0; !removed && spin < 1000000; ++spin) {
                astia::arch::cpu::relax();

                removed = astia::arch::unregister_irq_callback(line, _callback);
            }

            if (!removed)
                return false;

            _line   = 0;
            _legacy = false;

            return false;
        }

        return true;
    }

    bool pci_irq::claim_msix() {
        if (_device == nullptr || !_device->interrupt.msix)
            return false;

        if (!_route.request(*_device, &pci_irq::vector_entry, this))
            return false;

        if (!_route.program() || !_route.enable()) {
            (void) _route.release();

            _route = {};

            return false;
        }

        _legacy = false;
        _line   = _route.table_index();

        return true;
    }

    bool pci_irq::release_source() {
        if (!_active)
            return true;

        bool released = true;

        const bool was_polled = _polled_mode;

        if (was_polled) {
            _polled.stop();

            _polled_mode = false;
        }

        if (_legacy) {
            (void) astia::arch::mask_irq_handler(static_cast<u8>(_line));

            released =
                astia::arch::unregister_irq_callback(static_cast<u8>(_line), _callback);

            for (unsigned spin = 0; !released && spin < 1000000; ++spin) {
                astia::arch::cpu::relax();

                released = astia::arch::unregister_irq_callback(static_cast<u8>(_line),
                                                                _callback);
            }

            if (released) {
                _line   = 0;
                _legacy = false;
            }
        }
        else if (!was_polled) {
            (void) _route.disable();

            released = _route.release();
            _route   = {};
        }

        if (!released)
            return false;

        _active = false;
        _line   = 0;
        _legacy = false;

        return true;
    }

    bool pci_irq::unmask() {
        if (!_active)
            return false;

        if (_polled_mode)
            return _polled.start(1);

        if (_legacy)
            return astia::arch::unmask_irq_handler(static_cast<u8>(_line));

        return _route.unmask();
    }

    bool pci_irq::rebind(astia::hw::pci_device& device) {
        // Re-enumeration rebuilds the registry from scratch; a slot that
        // outlived its device is only reusable once every listener and the
        // in-flight dispatch are gone (release_source refuses the latter).
        if (_device == &device)
            return true;

        if (_listener_count != 0)
            return false;

        if (!release_source())
            return false;

        _device        = &device;
        _prefer_polled = false;

        return true;
    }

    irq* pci_irq_for(astia::hw::pci_device& device) {
        // Every slot, not count(): the registry may have holes after a
        // failed add, and count() only counts the live entries.
        for (u32 index = 0; index < astia::hw::pci_registry::max_devices; ++index) {
            auto* info = astia::hw::pci_devices().at_info(index);

            if (info == nullptr || &info->mutable_device() != &device)
                continue;

            core::spinlock_guard guard(slots_lock);

            irq_slot& slot = slots()[index];

            if (slot.used && !slot.value()->rebind(device))
                return nullptr;

            if (!slot.used) {
                auto* value = ::new (static_cast<void*>(slot.storage)) pci_irq{};

                value->reset(device);

                slot.used = true;
            }

            return slot.value();
        }

        return nullptr;
    }
} // namespace astia::dev
