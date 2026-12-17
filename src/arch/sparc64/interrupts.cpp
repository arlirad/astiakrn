// SPARC64 interrupt routing for the generic kernel.
//
// The sun4u interrupt sources are the %tick compare (level 14) and the
// Sabre/ebus lines, which are not wired into the generic IRQ dispatcher yet.
// This file provides the bookkeeping contract: claims, shared callback
// lists, vector allocation and the user-fault hooks.  Hardware dispatch will
// be added with the Sabre PCI host driver.

#include <astia/arch/interrupts.hpp>

namespace astia::arch {
    namespace {
        constexpr u8 irq_lines = 32;

        struct irq_slot {
            bool               used        = false;
            bool               dispatching = false;
            irq_handler        handler     = nullptr;
            irq_callback_enter enter       = nullptr;
            irq_callback_leave leave       = nullptr;
            void*              context     = nullptr;
            irq_callback*      callbacks   = nullptr;
        };

        irq_slot slots[irq_lines]{};

        u32 next_owner = 1;

        // Consumed by the fault path once the TL>1 C dispatcher lands.
        [[maybe_unused]] user_fault_handler        user_fault        = nullptr;
        [[maybe_unused]] user_fault_signal_handler user_fault_signal = nullptr;

        bool valid_line(u8 irq) {
            return irq < irq_lines;
        }
    } // namespace

    bool register_irq_handler(u8 irq, irq_handler handler) {
        return register_irq_handler(irq, handler, nullptr, nullptr, nullptr);
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        if (!valid_line(irq) || handler == nullptr || slots[irq].used)
            return false;

        slots[irq]         = irq_slot{};
        slots[irq].used    = true;
        slots[irq].handler = handler;
        slots[irq].enter   = enter;
        slots[irq].leave   = leave;
        slots[irq].context = context;

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (!valid_line(irq) || !slots[irq].used || callback.handler == nullptr)
            return false;

        callback.next        = slots[irq].callbacks;
        slots[irq].callbacks = &callback;

        return true;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        if (!valid_line(irq) || slots[irq].dispatching)
            return false;

        irq_callback** link = &slots[irq].callbacks;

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

    bool unregister_irq_handler(u8 irq) {
        if (!valid_line(irq) || !slots[irq].used || slots[irq].dispatching)
            return false;

        slots[irq] = irq_slot{};

        return true;
    }

    bool mask_irq_handler(u8 irq) {
        return valid_line(irq) && slots[irq].used;
    }

    bool unmask_irq_handler(u8 irq) {
        return valid_line(irq) && slots[irq].used;
    }

    bool route_gsi(u8, u64, u8) {
        // No IOAPIC on sun4u; the Sabre routes its own lines.
        return false;
    }

    bool register_interrupt_vector(interrupt_vector_handler handler, void*,
                                   interrupt_vector&        route) {
        if (handler == nullptr)
            return false;

        route = interrupt_vector{next_owner, next_owner};

        ++next_owner;

        return true;
    }

    bool unregister_interrupt_vector(interrupt_vector route) {
        return route.valid();
    }

    bool mask_interrupt_vector(interrupt_vector route) {
        return route.valid();
    }

    bool unmask_interrupt_vector(interrupt_vector route) {
        return route.valid();
    }

    bool interrupt_vector_message(interrupt_vector, msi_message&) {
        // sun4u has no MSI; devices use the Sabre's wired lines.
        return false;
    }

    bool register_user_fault_handler(user_fault_handler handler) {
        user_fault = handler;

        return true;
    }

    /// Offer one ring-3 fault to the process layer's resolver (registered by
    /// signal_delivery).  True = repaired, retry the faulting instruction.
    bool resolve_user_fault(u64 addr, bool write) {
        return user_fault != nullptr && user_fault(addr, write);
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        user_fault_signal = handler;

        return true;
    }
} // namespace astia::arch
