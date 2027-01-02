#pragma once

#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/dev/irq.hpp>
#include <astia/dev/polled_irq.hpp>
#include <astia/hw/pci.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::dev {
    /// Interrupt source of one PCI function.  The source chooses the first
    /// usable message-signaled route (MSI-X, then MSI), falls back to the
    /// platform-routed legacy INTx line, and finally to a timer-backed polled
    /// source.  The handle is shared by every listener of the source; the
    /// source is claimed while at least one listener is attached.
    ///
    /// INTx lines are shared between functions too.  The controller mask is
    /// line-wide (the arch layer's mask/unmask gates every user), while the
    /// per-function mask is the PCI command register's INTx-disable bit,
    /// which this class clears on claim and sets on release.  A release
    /// re-enables the line whenever another claim remains.
    class pci_irq final : public irq {
        public:
        static constexpr u32 max_listeners = 4;

        pci_irq() = default;

        explicit pci_irq(astia::hw::pci_device&               device,
                         const astia::hw::pci_interrupt_info* msi_capability = nullptr)
            : _device(&device),
              _msi_capability(msi_capability != nullptr
                                  ? msi_capability
                                  : astia::hw::pci_msi_capability(device)) {}

        ~pci_irq() override;

        pci_irq(const pci_irq&)            = delete;
        pci_irq& operator=(const pci_irq&) = delete;

        /// Bind the slot to a device and keep it alive: the registry may be
        /// cleared before the source is torn down, and releasing a message
        /// route still needs the device's config space and BAR state.
        void reset(const astia::mm::shptr<astia::hw::pci_device_info>& device) {
            _device_ref     = device;
            _device         = device ? &device->mutable_device() : nullptr;
            _msi_capability = device ? astia::hw::pci_msi_capability(*device) : nullptr;
        }

        bool attach(irqable& listener) override;
        /// Refused (false) while a dispatch snapshot is live or the source
        /// is closing: the caller must keep the listener alive and retry.
        bool detach(irqable& listener) override;
        bool unmask() override;

        bool active() const override {
            return _active.load();
        }

        bool message_signaled() const override {
            return _active.load() && !_legacy && !_polled_mode;
        }

        bool polled() const override {
            return _polled_mode;
        }

        u32 line() const override {
            return _line;
        }

        void prefer_polled(bool value) override {
            _prefer_polled = value;
        }

        private:
        static void legacy_entry(void* context);
        static void vector_entry(void* context);
        static void poll_entry(void* context);

        /// Runs in interrupt context: every attached listener gets its
        /// virtual irq() in attachment order.
        void dispatch();

        bool claim_source();
        bool release_source();
        bool claim_legacy();
        bool claim_msix();
        bool claim_msi();

        /// Point a spent slot at the device now occupying its registry
        /// index.  Refused while a listener or an in-flight dispatch still
        /// owns the old source, so the caller never tears down live state.
        bool rebind(const astia::mm::shptr<astia::hw::pci_device_info>& device);

        friend irq* pci_irq_for(astia::hw::pci_device& device);

        /// IRQ-safe lock over the listener array, its count, _closing, and
        /// _dispatch_in_flight.  Dispatch snapshots the array under it and
        /// releases it before calling listeners, so callbacks may re-enter
        /// attach/detach and no lock is held across arbitrary driver code.
        astia::core::spinlock _listeners_lock{};

        /// Number of dispatches whose snapshot is still live, protected by
        /// _listeners_lock.  A detach is refused while it is nonzero so a
        /// listener cannot be destroyed while a callback snapshot uses it.
        u32 _dispatch_in_flight = 0;

        /// One attached listener and how many dispatch snapshots currently
        /// hold it.  Snapshots are refused for a slot removed by a failed
        /// attach, so waiting for only this listener's count cannot deadlock
        /// against a dispatch that never referenced it.
        struct listener_slot {
            irqable* listener  = nullptr;
            u32      in_flight = 0;
        };

        /// Strong reference to the device the slot is bound to.  It keeps
        /// _device valid across a registry clear: teardown of the old source
        /// runs against the live object, and only then is the reference
        /// dropped for the new one.
        astia::mm::shptr<astia::hw::pci_device_info> _device_ref{};
        astia::hw::pci_device*                       _device = nullptr;
        astia::hw::pci_msix_route                    _route{};
        astia::arch::irq_callback                    _callback{};
        polled_irq                                   _polled{};
        listener_slot                                _listeners[max_listeners]{};
        u32                                          _listener_count = 0;
        u32                                          _line           = 0;
        u32                                          _intid          = 0;
        bool                                         _legacy         = false;
        bool                                         _platform_line  = false;
        bool                                         _polled_mode    = false;
        bool                                         _prefer_polled  = false;
        /// Serialises source lifecycle operations (attach, detach, rebind).
        /// Dispatch still runs linked listeners while it is set, so a pending
        /// level-triggered line can be acknowledged while attach unmask runs.
        bool _closing = false;
        /// Read from dispatch and the public accessors, written while
        /// _closing is set, so it is atomic rather than lock-guarded.
        astia::atomic<bool> _active{false};

        /// Appended after the published fields: the MSI route and the cached
        /// capability descriptor must not shift any pre-existing member.
        astia::hw::pci_msi_route             _msi_route{};
        const astia::hw::pci_interrupt_info* _msi_capability = nullptr;
    };

    /// The shared interrupt handle of a PCI function, owned by the layer that
    /// can route it.  Callers attach it to the function's device_info.
    irq* pci_irq_for(astia::hw::pci_device& device);
} // namespace astia::dev
