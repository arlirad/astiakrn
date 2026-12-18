#include <astia/arch/interrupts.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/common.hpp>

#include "irq_dispatch.hpp"
#include "pci_intx.hpp"

namespace astia::arch {
    namespace {
        constexpr u32 irq_lines = 256;

        /// One interrupt line's claim plus its shared callback list.  Every
        /// field is protected by the line's lock; the callback links are
        /// additionally published atomically because a dispatch walks them
        /// after dropping the lock.
        struct irq_route {
            irq_handler        handler   = nullptr;
            irq_callback_enter enter     = nullptr;
            irq_callback_leave leave     = nullptr;
            void*              context   = nullptr;
            irq_callback*      callbacks = nullptr;
            u32                in_flight = 0;
            /// Nesting count of mask requests.  The controller line is
            /// disabled only on 0 -> 1 and re-enabled on 1 -> 0, so one
            /// listener's mask cannot silence the others and the last
            /// unmask really opens the line.
            u32  masks = 0;
            bool used  = false;
        };

        irq_route routes[irq_lines]{};

        /// One lock per line.  Registration, mask state, the in-flight count
        /// and unlink all run under it, so no dispatch can enter between the
        /// in-flight check and an unlink.  A dispatch drops it before calling
        /// handlers; callback registration only appends.
        core::spinlock line_locks[irq_lines]{};

        /// Orders mask/unmask pairs across CPUs: the mask count and the
        /// controller state change as one operation, so the hardware cannot
        /// end up disabled while the count says every user unmasked.
        core::spinlock mask_lock;

        /// Nesting depth of the whole IRQ service (acknowledge..EOI).
        /// Atomic: a second CPU may dispatch while this one registers.
        u32 irq_dispatch_depth = 0;

        [[nodiscard]] u32 dispatch_depth_value() {
            return astia::atomic_ref<u32>(irq_dispatch_depth)
                .load(astia::memory_order::acquire);
        }

        void enter_line_dispatch() {
            (void) astia::atomic_ref<u32>(irq_dispatch_depth)
                .fetch_add(1, astia::memory_order::acq_rel);
        }

        void leave_line_dispatch() {
            (void) astia::atomic_ref<u32>(irq_dispatch_depth)
                .fetch_sub(1, astia::memory_order::release);
        }

        [[nodiscard]] core::spinlock& line_lock(u8 irq) {
            return line_locks[irq];
        }

        [[nodiscard]] irq_callback* callback_head(irq_route& route) {
            return astia::atomic_ref<irq_callback*>(route.callbacks)
                .load(astia::memory_order::acquire);
        }

        [[nodiscard]] irq_callback* callback_next(irq_callback& node) {
            return astia::atomic_ref<irq_callback*>(node.next).load(
                astia::memory_order::acquire);
        }

        void publish_next(irq_callback& node, irq_callback* value) {
            astia::atomic_ref<irq_callback*>(node.next).store(
                value, astia::memory_order::release);
        }

        void publish_head(irq_route& route, irq_callback* value) {
            astia::atomic_ref<irq_callback*>(route.callbacks)
                .store(value, astia::memory_order::release);
        }

        constexpr usz max_mmio_reservations = 64;

        struct mmio_reservation {
            u64  base            = 0;
            u64  size            = 0;
            u64  virtual_address = 0;
            bool used            = false;
        };

        mmio_reservation reservations[max_mmio_reservations]{};

        [[nodiscard]] bool ranges_overlap(u64 first, u64 first_size, u64 second,
                                          u64 second_size) {
            return first < second + second_size && second < first + first_size;
        }
    } // namespace

    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes) {
        for (const mmio_reservation& reservation : reservations) {
            if (reservation.used &&
                ranges_overlap(base, mapped_bytes, reservation.base, reservation.size))
                return mmio_conflict_status::generic_owned;
        }

        return mmio_conflict_status::direct_mapped;
    }

    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address) {
        if (mapped_bytes == 0 || (base & (mm::page_size - 1)) != 0 ||
            (mapped_bytes & (mm::page_size - 1)) != 0)
            return mmio_reserve_result::invalid;

        for (const mmio_reservation& reservation : reservations) {
            if (reservation.used &&
                ranges_overlap(base, mapped_bytes, reservation.base, reservation.size))
                return mmio_reserve_result::busy;
        }

        for (mmio_reservation& reservation : reservations) {
            if (!reservation.used) {
                reservation = {base, mapped_bytes, virtual_address, true};

                return mmio_reserve_result::ok;
            }
        }

        return mmio_reserve_result::full;
    }

    bool mmio_release_generic(u64 virtual_address, u64 mapped_bytes) {
        for (mmio_reservation& reservation : reservations) {
            if (reservation.used && reservation.virtual_address == virtual_address &&
                reservation.size == mapped_bytes) {
                reservation = {};

                return true;
            }
        }

        return false;
    }

    bool register_irq_handler(u8 irq, irq_handler handler) {
        return register_irq_handler(irq, handler, nullptr, nullptr, nullptr);
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        if (handler == nullptr)
            return false;

        astia::arch::interrupt_spinlock_guard guard(line_lock(irq));

        irq_route& route = routes[irq];

        if (route.used)
            return false;

        // Claiming the line installs the handler; callbacks may already be
        // linked to it (a PCI INTx bridge registers its callback before it
        // routes the line), so the list must survive the claim.
        route.used    = true;
        route.handler = handler;
        route.enter   = enter;
        route.leave   = leave;
        route.context = context;

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (callback.handler == nullptr || callback_next(callback) != nullptr)
            return false;

        // The line lock serialises appends: two registrations racing would
        // otherwise both link from the same tail and lose one.
        astia::arch::interrupt_spinlock_guard guard(line_lock(irq));

        irq_route& route = routes[irq];

        irq_callback* node = callback_head(route);

        if (node == nullptr) {
            publish_head(route, &callback);

            return true;
        }

        // Append: the contract dispatches listeners in registration order.
        while (node != nullptr) {
            if (node == &callback)
                return false;

            irq_callback* next = callback_next(*node);
            if (next == nullptr) {
                publish_next(*node, &callback);

                return true;
            }

            node = next;
        }

        return false;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        astia::arch::interrupt_spinlock_guard guard(line_lock(irq));

        irq_route& route = routes[irq];

        // A dispatch in flight may be walking the list; unlinking would free
        // the callback under it.  The owner retries once references drain.
        // The line must also be masked: the depth check only closes the
        // window on a dispatch already running, not on one that starts
        // during the unlink.  in_flight is checked under the same lock a
        // dispatch takes to enter, so there is no check-then-unlink gap.
        if (dispatch_depth_value() != 0 || route.masks == 0 || route.in_flight != 0)
            return false;

        if (callback_head(route) == &callback) {
            publish_head(route, callback_next(callback));
            publish_next(callback, nullptr);

            return true;
        }

        for (irq_callback* node = callback_head(route); node != nullptr;
             node               = callback_next(*node)) {
            if (callback_next(*node) != &callback)
                continue;

            publish_next(*node, callback_next(callback));
            publish_next(callback, nullptr);

            return true;
        }

        return false;
    }

    bool route_gsi(u8, u64, u8) {
        // No IOAPIC on ARM: legacy PCI INTx routing is not available.
        return false;
    }

    bool mask_irq_handler(u8 irq) {
        // Held across the count update and the controller write: two CPUs
        // masking/unmasking must not leave the hardware in the opposite
        // state of the count.
        astia::arch::interrupt_spinlock_guard order(mask_lock);

        bool disable = false;

        {
            astia::arch::interrupt_spinlock_guard guard(line_lock(irq));

            irq_route& route = routes[irq];

            if (!route.used && callback_head(route) == nullptr)
                return false;

            ++route.masks;

            disable = route.masks == 1;
        }

        // Quiet the controller on the first mask only: an INTx route
        // disables its SPI here, so a still-asserted level line stops
        // reaching the CPU.  Other users keep their claim.
        if (disable)
            (void) armv7::set_pci_intx_line_enabled(irq, false);

        return true;
    }

    bool unmask_irq_handler(u8 irq) {
        astia::arch::interrupt_spinlock_guard order(mask_lock);

        bool enable = false;

        {
            astia::arch::interrupt_spinlock_guard guard(line_lock(irq));

            irq_route& route = routes[irq];

            if (!route.used && callback_head(route) == nullptr)
                return false;

            if (route.masks != 0)
                --route.masks;

            enable = route.masks == 0;
        }

        // The last unmask reopens the line; a level line that stayed
        // asserted fires again once its listeners are reachable.
        if (enable)
            (void) armv7::set_pci_intx_line_enabled(irq, true);

        return true;
    }

    bool unregister_irq_handler(u8 irq) {
        astia::arch::interrupt_spinlock_guard guard(line_lock(irq));

        irq_route& route = routes[irq];

        // As in unregister_irq_callback: a masked line is the contract, and
        // a callback still linked to the line is not ours to drop.
        if (!route.used || dispatch_depth_value() != 0 || route.masks == 0 ||
            route.in_flight != 0 || callback_head(route) != nullptr)
            return false;

        route.handler = nullptr;
        route.enter   = nullptr;
        route.leave   = nullptr;
        route.context = nullptr;
        route.used    = false;

        return true;
    }

    void enter_irq_dispatch() {
        enter_line_dispatch();
    }

    void leave_irq_dispatch() {
        leave_line_dispatch();
    }

    bool dispatch_irq_handler(u8 irq) {
        irq_route& route = routes[irq];

        irq_handler        handler = nullptr;
        irq_callback_enter enter   = nullptr;
        irq_callback_leave leave   = nullptr;
        void*              context = nullptr;

        {
            astia::arch::interrupt_spinlock_guard guard(line_lock(irq));

            if (route.masks != 0 || (!route.used && callback_head(route) == nullptr))
                return false;

            // Enter under the same lock unregister checks: an unlink can
            // only proceed once this dispatch is accounted and finished.
            ++route.in_flight;

            handler = route.handler;
            enter   = route.enter;
            leave   = route.leave;
            context = route.context;
        }

        // Hold the depth guard across the guard, the handler, the listeners
        // and leave(): every one of them is code that a teardown could
        // otherwise unlink while it runs.
        enter_line_dispatch();

        bool entered = true;

        if (enter != nullptr)
            entered = enter(context);

        if (entered) {
            if (handler != nullptr)
                handler();

            for (irq_callback* callback = callback_head(route); callback != nullptr;
                 callback               = callback_next(*callback)) {
                if (callback->handler != nullptr)
                    callback->handler(callback->context);
            }

            if (leave != nullptr)
                leave(context);
        }

        leave_line_dispatch();

        {
            astia::arch::interrupt_spinlock_guard guard(line_lock(irq));

            if (route.in_flight != 0)
                --route.in_flight;
        }

        // A refused enter ran nothing; report it like the previous table.
        return entered;
    }

    bool register_interrupt_vector(interrupt_vector_handler, void*,
                                   interrupt_vector& route) {
        route = {};

        // No MSI/ITS on the GICv2 path yet.
        return false;
    }

    bool unregister_interrupt_vector(interrupt_vector) {
        return false;
    }

    bool mask_interrupt_vector(interrupt_vector) {
        return false;
    }

    bool unmask_interrupt_vector(interrupt_vector) {
        return false;
    }

    bool interrupt_vector_message(interrupt_vector, msi_message&) {
        return false;
    }
} // namespace astia::arch
