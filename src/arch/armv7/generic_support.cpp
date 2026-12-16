#include <astia/arch/interrupts.hpp>
#include <astia/common.hpp>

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
    } // namespace

    bool register_irq_handler(u8 irq, irq_handler handler) {
        return register_irq_handler(irq, handler, nullptr, nullptr, nullptr);
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        if (handler == nullptr || routes[irq].used)
            return false;

        routes[irq] = irq_route{};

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
