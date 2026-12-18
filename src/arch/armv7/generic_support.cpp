#include <astia/arch/interrupts.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/common.hpp>

#include "irq_dispatch.hpp"

namespace astia::arch {
    namespace {
        constexpr u32 irq_lines = 256;

        /// One interrupt line's claim plus its shared callback list.  The
        // GICv2 dispatch in the boot stage calls into this table; masking is
        // tracked here until the distributor is wired to it.
        struct irq_route {
            bool               used      = false;
            irq_handler        handler   = nullptr;
            irq_callback_enter enter     = nullptr;
            irq_callback_leave leave     = nullptr;
            void*              context   = nullptr;
            irq_callback*      callbacks = nullptr;
        };

        irq_route routes[irq_lines]{};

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
        if (handler == nullptr || routes[irq].used)
            return false;

        // Claiming the line installs the handler; callbacks may already be
        // linked to it (a PCI INTx bridge registers its callback before it
        // routes the line), so the list must survive the claim.
        routes[irq].used    = true;
        routes[irq].handler = handler;
        routes[irq].enter   = enter;
        routes[irq].leave   = leave;
        routes[irq].context = context;

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (callback.handler == nullptr || callback.next != nullptr)
            return false;

        callback.next         = routes[irq].callbacks;
        routes[irq].callbacks = &callback;

        return true;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        irq_callback** link = &routes[irq].callbacks;

        while (*link != nullptr) {
            if (*link == &callback) {
                *link         = callback.next;
                callback.next = nullptr;

                return true;
            }

            link = &(*link)->next;
        }

        return false;
    }

    bool route_gsi(u8, u64, u8) {
        // No IOAPIC on ARM: legacy PCI INTx routing is not available.
        return false;
    }

    bool mask_irq_handler(u8 irq) {
        return routes[irq].used;
    }

    bool unmask_irq_handler(u8 irq) {
        return routes[irq].used;
    }

    bool unregister_irq_handler(u8 irq) {
        if (!routes[irq].used)
            return false;

        routes[irq] = irq_route{};

        return true;
    }

    bool dispatch_irq_handler(u8 irq) {
        irq_route& route = routes[irq];

        if (!route.used || route.handler == nullptr)
            return false;

        if (route.enter != nullptr && !route.enter(route.context))
            return false;

        route.handler();

        for (irq_callback* callback = route.callbacks; callback != nullptr;
             callback               = callback->next) {
            if (callback->handler != nullptr)
                callback->handler(callback->context);
        }

        if (route.leave != nullptr)
            route.leave(route.context);

        return true;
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
