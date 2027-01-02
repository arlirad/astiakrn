#include <astia/acpi.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/pci_intx.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/dev/pci_irq.hpp>
#include <astia/di/context.hpp>
#include <astia/hw/pci.hpp>

void* operator new(astia::usz size, void* where) noexcept;

namespace astia::dev {
    namespace {
        struct irq_slot {
            alignas(pci_irq) u8 storage[sizeof(pci_irq)];
            bool used = false;
            /// A rebind is running outside the slot lock; another lookup
            /// must not touch the same slot until it finishes.
            bool busy = false;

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
        /// context, never through this table.  A slot rebound runs outside
        /// this lock, guarded by irq_slot::busy.
        core::spinlock slots_lock;
    } // namespace

    pci_irq::~pci_irq() {
        (void) release_source();
    }

    void pci_irq::dispatch() {
        irqable* snapshot[max_listeners]{};

        u32 slots[max_listeners]{};

        u32 count = 0;

        {
            // Snapshot under the IRQ-safe lock and release it before invoking
            // arbitrary driver code: a callback may re-enter attach/detach or
            // wait for IRQ progress without deadlocking on _listeners_lock.
            // Linked listeners keep running while a lifecycle operation is
            // closing: a pending level-triggered line must be acknowledged
            // even when it fires while attach is opening the gate, or the
            // device keeps asserting it and the interrupt storms forever.
            astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

            if (!_active.load() || _listener_count == 0)
                return;

            for (u32 index = 0; index < _listener_count; ++index) {
                if (_listeners[index] == nullptr)
                    continue;

                slots[count]    = index;
                snapshot[count] = _listeners[index];

                ++_listener_in_flight[index];
                ++count;
            }

            if (count == 0)
                return;

            ++_dispatch_in_flight;
        }

        for (u32 index = 0; index < count; ++index) {
            if (snapshot[index] != nullptr)
                snapshot[index]->irq();
        }

        {
            astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

            for (u32 index = 0; index < count; ++index) {
                if (_listener_in_flight[slots[index]] != 0)
                    --_listener_in_flight[slots[index]];
            }

            if (_dispatch_in_flight != 0)
                --_dispatch_in_flight;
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
        bool first = false;

        {
            astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

            if (_closing || _device == nullptr || _listener_count == max_listeners)
                return false;

            for (u32 index = 0; index < _listener_count; ++index) {
                if (_listeners[index] == &listener)
                    return false;
            }

            first    = _listener_count == 0;
            _closing = true;
        }

        // Claim outside the listener lock: it programs the controller and
        // may retry an unregister; already linked listeners still dispatch.
        if (first && !claim_source()) {
            astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

            _closing = false;

            return false;
        }

        u32 slot = 0;

        {
            astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

            slot                      = _listener_count++;
            _listeners[slot]          = &listener;
            _listener_in_flight[slot] = 0;
        }

        // All-or-nothing: the listener is linked before the gate opens (so
        // the interrupt finds it), and a refused unmask unwinds the attach.
        // An interrupt that fires while unmask opens the gate dispatches the
        // linked listener; if unmask then fails, removal waits only for
        // dispatches that snapshotted this listener before the caller may
        // destroy it.  A re-entrant attach from a callback cannot wait on the
        // dispatch that is executing it because that snapshot predates this
        // slot.
        const bool opened = unmask();
        if (!opened) {
            bool draining = false;

            {
                astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

                // _closing serialises every other array mutation, so this
                // attach's slot is still the last live entry.
                _listeners[slot] = nullptr;

                --_listener_count;

                draining = _listener_in_flight[slot] != 0;
            }

            while (draining) {
                astia::arch::cpu::relax();

                astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

                draining = _listener_in_flight[slot] != 0;
            }

            if (first)
                (void) release_source();
        }

        {
            astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

            _closing = false;
        }

        return opened;
    }

    bool pci_irq::detach(irqable& listener) {
        {
            astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

            // A live dispatch snapshot owns raw listener pointers; refusing
            // here makes the caller retry after the callback drains instead
            // of freeing a listener still being invoked.
            if (_closing || _dispatch_in_flight != 0)
                return false;

            u32 index = 0;

            while (index < _listener_count && _listeners[index] != &listener) {
                ++index;
            }

            if (index == _listener_count)
                return false;

            // Other listeners keep the source; the array is compacted under
            // the lock, with no dispatch snapshot in flight to observe it.
            if (_listener_count != 1) {
                for (u32 next = index + 1; next < _listener_count; ++next) {
                    _listeners[next - 1]          = _listeners[next];
                    _listener_in_flight[next - 1] = _listener_in_flight[next];
                }

                --_listener_count;

                _listeners[_listener_count]          = nullptr;
                _listener_in_flight[_listener_count] = 0;

                return true;
            }

            _closing = true;
        }

        // Release outside the listener lock: the arch layer may retry until a
        // running dispatch drains.  A refused release keeps the listener so
        // teardown can retry.
        const bool released = release_source();

        {
            astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

            _closing = false;

            if (released) {
                _listeners[0]          = nullptr;
                _listener_in_flight[0] = 0;
                _listener_count        = 0;
            }
        }

        return released;
    }

    bool pci_irq::claim_source() {
        if (!_prefer_polled) {
            if (claim_msix()) {
                _active.store(true);

                return true;
            }

            // A failed MSI-X claim that could not release itself keeps its
            // route: do not hide it behind MSI or the polled fallback.
            if (_route.registered() || _route.active())
                return false;

            if (claim_msi()) {
                _active.store(true);

                return true;
            }

            if (_msi_route.registered() || _msi_route.active())
                return false;
        }

        if (claim_legacy()) {
            _active.store(true);

            return true;
        }

        // No hardware source: the platform (not the device) is at fault, so
        // fall back to the timer-backed source and keep the listener list.
        _polled.configure(&pci_irq::poll_entry, this);

        _polled_mode = true;

        _active.store(true);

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

        _line          = line;
        _intid         = intid;
        _platform_line = platform_routed;
        _legacy        = true;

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
            // object.
            (void) astia::arch::mask_irq_handler(line);

            bool removed = astia::arch::unregister_irq_callback(line, _callback);

            for (unsigned spin = 0; !removed && spin < 1000000; ++spin) {
                astia::arch::cpu::relax();

                removed = astia::arch::unregister_irq_callback(line, _callback);
            }

            if (!removed)
                return false;

            (void) astia::hw::pci_write16(*_device, 0x04, command);

            _line          = 0;
            _intid         = 0;
            _platform_line = false;
            _legacy        = false;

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
            // Only forget the route once it really released; otherwise keep
            // it so a later release_source/rebind retries the teardown
            // instead of leaking the vector and its BAR mapping.
            if (!_route.release())
                return false;

            _route = {};

            return false;
        }

        _legacy = false;
        _line   = _route.table_index();

        return true;
    }

    bool pci_irq::claim_msi() {
        if (_device == nullptr || _msi_capability == nullptr)
            return false;

        if (!_msi_route.request(*_device, *_msi_capability, &pci_irq::vector_entry, this))
            return false;

        if (!_msi_route.program() || !_msi_route.enable()) {
            if (!_msi_route.release())
                return false;

            _msi_route = {};

            return false;
        }

        _legacy = false;
        _line   = 0;

        return true;
    }

    bool pci_irq::release_source() {
        // A failed claim can leave a registered route behind even though the
        // source never became active; it still owns a vector and a mapping.
        const bool has_route = _route.registered() || _route.active() ||
                               _msi_route.registered() || _msi_route.active();

        if (!_active.load() && !has_route)
            return true;

        bool released = true;

        const bool was_polled = _polled_mode;

        if (was_polled) {
            _polled.stop();

            _polled_mode = false;
        }

        if (_legacy) {
            // The unregister contract requires a masked line, and masking
            // really disables the SPI (or the PIC) on this port.
            (void) astia::arch::mask_irq_handler(static_cast<u8>(_line));

            released =
                astia::arch::unregister_irq_callback(static_cast<u8>(_line), _callback);

            for (unsigned spin = 0; !released && spin < 1000000; ++spin) {
                astia::arch::cpu::relax();

                released = astia::arch::unregister_irq_callback(static_cast<u8>(_line),
                                                                _callback);
            }

            if (released) {
                // Drop this claim's route.  The last claim keeps the SPI
                // masked and drops its handler; while another claim remains,
                // reopen the line for it - one device detaching must not
                // silence the others sharing the INTx line.
                u32 remaining = 0;

                if (_platform_line)
                    (void) astia::arch::release_pci_intx(static_cast<u8>(_line), _intid,
                                                         remaining);

                if (remaining != 0)
                    (void) astia::arch::unmask_irq_handler(static_cast<u8>(_line));

                // Shut INTx off at this function so a still asserted level
                // line cannot keep signalling for the released device.
                const u16 command = astia::hw::pci_read16(*_device, 0x04);

                (void) astia::hw::pci_write16(*_device, 0x04,
                                              static_cast<u16>(command | (1u << 10)));

                _line          = 0;
                _intid         = 0;
                _platform_line = false;
                _legacy        = false;
            }
        }
        else if (!was_polled || has_route) {
            (void) _route.disable();

            const bool msix_released = _route.release();
            if (msix_released)
                _route = {};

            (void) _msi_route.disable();

            const bool msi_released = _msi_route.release();
            if (msi_released)
                _msi_route = {};

            released = msix_released && msi_released;
        }

        if (!released)
            return false;

        _active.store(false);

        _line          = 0;
        _intid         = 0;
        _platform_line = false;
        _legacy        = false;

        return true;
    }

    bool pci_irq::unmask() {
        if (!_active.load())
            return false;

        if (_polled_mode)
            return _polled.start(1);

        // The arch unmask opens the controller line (the ARMv7 INTx route
        // enables its SPI here), and attach calls it only after the listener
        // is linked, so a pending INTx always finds its callback.
        if (_legacy)
            return astia::arch::unmask_irq_handler(static_cast<u8>(_line));

        if (_route.registered())
            return _route.unmask();

        return _msi_route.unmask();
    }

    bool pci_irq::rebind(const astia::mm::shptr<astia::hw::pci_device_info>& info) {
        // Re-enumeration rebuilds the registry from scratch; a slot that
        // outlived its device is only reusable once every listener and the
        // in-flight dispatch are gone (release_source refuses the latter).
        // The slot keeps a reference to the old device, so the release below
        // never runs against freed memory.
        if (!info)
            return false;

        astia::hw::pci_device& device = info->mutable_device();

        {
            astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

            if (_closing || _dispatch_in_flight != 0)
                return false;

            if (_device == &device) {
                _device_ref     = info;
                _msi_capability = astia::hw::pci_msi_capability(*info);

                return true;
            }

            if (_listener_count != 0)
                return false;

            _closing = true;
        }

        const bool released = release_source();

        // Keep the old device alive until the listener lock is released.
        astia::mm::shptr<astia::hw::pci_device_info> retired;

        {
            astia::arch::interrupt_spinlock_guard guard(_listeners_lock);

            _closing = false;

            if (!released)
                return false;

            retired         = _device_ref;
            _device_ref     = info;
            _device         = &device;
            _msi_capability = astia::hw::pci_msi_capability(*info);

            _prefer_polled = false;
        }

        return true;
    }

    irq* pci_irq_for(astia::hw::pci_device& device) {
        // Every slot, not count(): the registry may have holes after a
        // failed add, and count() only counts the live entries.
        for (u32 index = 0; index < astia::hw::pci_registry::max_devices; ++index) {
            auto info =
                di::current().resolve<astia::hw::pci_registry>()->shared_at(index);

            if (!info || &info->mutable_device() != &device)
                continue;

            pci_irq* value = nullptr;

            bool rebind = false;

            {
                // The slot lock only guards slot state.  Releasing the old
                // source (vector unregister, BAR unmap, config writes) runs
                // outside it, so a slow teardown cannot block the table.
                core::spinlock_guard guard(slots_lock);

                irq_slot& slot = slots()[index];

                if (slot.busy)
                    return nullptr;

                if (slot.used) {
                    slot.busy = true;
                    rebind    = true;
                    value     = slot.value();
                }
                else {
                    value = ::new (static_cast<void*>(slot.storage)) pci_irq{};

                    value->reset(info);

                    slot.used = true;
                }
            }

            if (!rebind)
                return value;

            const bool rebound = value->rebind(info);

            {
                core::spinlock_guard guard(slots_lock);

                slots()[index].busy = false;
            }

            return rebound ? value : nullptr;
        }

        return nullptr;
    }
} // namespace astia::dev
