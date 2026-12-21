// SPARC64 interrupt routing for the generic kernel.
//
// The sun4u interrupt sources are the %tick compare (level 14, handled in
// traps.S) and the Sabre/ebus lines.  A Sabre line is delivered to the CPU as
// TT_IVEC (0x60) with the INO read back through ASI_INTR_R; this file owns the
// per-line slot table, the dispatch of a delivered INO and the user-fault
// hooks.  The Sabre register programming lives in pci_intx.cpp.

#include <astia/arch/interrupts.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

#include "sabre_intx.hpp"

namespace astia::arch {
    namespace {
        constexpr u8 irq_lines = 64;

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

        // One lock for the table: registrations run in process context and
        // dispatch runs in interrupt context, so both sides take it with
        // interrupts masked (astiakrn#850).
        core::spinlock slots_lock;

        u32 next_owner = 1;

        // Consumed by the fault path once the TL>1 C dispatcher lands.
        [[maybe_unused]] user_fault_handler        user_fault        = nullptr;
        [[maybe_unused]] user_fault_signal_handler user_fault_signal = nullptr;

        bool valid_line(u8 irq) {
            return irq < irq_lines;
        }

        /// Run one line's handler table entry and callback list.  The lock is
        /// not held across the calls: a handler may mask the line, and
        /// unregistration refuses while `dispatching` is set anyway.
        void dispatch_line(u8 irq) {
            if (!valid_line(irq))
                return;

            irq_handler   handler   = nullptr;
            irq_callback* callbacks = nullptr;

            {
                interrupt_spinlock_guard guard(slots_lock);

                if (!slots[irq].used || slots[irq].dispatching)
                    return;

                slots[irq].dispatching = true;
                handler                = slots[irq].handler;
                callbacks              = slots[irq].callbacks;
            }

            if (handler != nullptr)
                handler();

            for (irq_callback* callback = callbacks; callback != nullptr;
                 callback               = callback->next) {
                callback->handler(callback->context);
            }

            interrupt_spinlock_guard guard(slots_lock);

            slots[irq].dispatching = false;
        }
    } // namespace

    bool register_irq_handler(u8 irq, irq_handler handler) {
        return register_irq_handler(irq, handler, nullptr, nullptr, nullptr);
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        interrupt_spinlock_guard guard(slots_lock);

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
        interrupt_spinlock_guard guard(slots_lock);

        if (!valid_line(irq) || callback.handler == nullptr)
            return false;

        callback.next        = slots[irq].callbacks;
        slots[irq].callbacks = &callback;
        // A line with listeners is a live line even without a table handler.
        slots[irq].used = true;

        return true;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        interrupt_spinlock_guard guard(slots_lock);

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
        interrupt_spinlock_guard guard(slots_lock);

        if (!valid_line(irq) || !slots[irq].used || slots[irq].dispatching)
            return false;

        slots[irq] = irq_slot{};

        return true;
    }

    bool mask_irq_handler(u8 irq) {
        if (!valid_line(irq))
            return false;

        return sparc64::sabre_line_enabled(irq, false);
    }

    bool unmask_irq_handler(u8 irq) {
        if (!valid_line(irq))
            return false;

        return sparc64::sabre_line_enabled(irq, true);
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

    // C half of the TT_IVEC entry in traps.S: read the delivered vector, run
    // the line, then acknowledge it at the Sabre and drop the ivec status.
    extern "C" void astia_sparc64_ivec_dispatch() {
        u64 status = 0;
        u64 data   = 0;

        __asm__ volatile("ldxa [%%g0] 0x49, %0" : "=r"(status) : : "memory");
        __asm__ volatile("ldxa [%%g0] 0x7f, %0" : "=r"(data) : : "memory");

        (void) status;

        // ivec_data[0] = (0x1f << 6) | ino.
        const u32 ino = static_cast<u32>(data & 0x3f);

        if (ino < 32)
            dispatch_line(static_cast<u8>(ino));

        sparc64::sabre_acknowledge(ino);

        // ASI_INTR_RECEIVE write clears the receive status (bit 0x20).
        __asm__ volatile("stxa %%g0, [%%g0] 0x49" : : : "memory");
    }
} // namespace astia::arch
