#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/mips/cp0.hpp>
#include <astia/atomic.hpp>

// Interrupt-vector registry for the MIPS64 stage.  There is no generic
// MSI/vector owner yet (Malta routes legacy ISA IRQs through the PIIX4 pair),
// so the registry is fail-closed: registration returns false and no route is
// produced.  The legacy IRQ handler path is the one that will be filled in.

namespace astia::arch {
    namespace {
        constexpr u8 irq_lines = 16;

        struct irq_line {
            irq_callback* callbacks = nullptr;
            bool          claimed   = false;
            bool          masked    = false;
            bool          in_flight = false;
        };

        irq_line lines[irq_lines]{};

        irq_handler        line_handlers[irq_lines]{};
        irq_callback_enter line_enters[irq_lines]{};
        irq_callback_leave line_leaves[irq_lines]{};
        void*              line_guard_contexts[irq_lines]{};
    } // namespace

    void dispatch_irq(u8 irq) {
        // A masked line is skipped whole - handler, callbacks and guard alike -
        // so a controller that cannot mask in hardware still gates dispatch
        // (the contract in <astia/arch/interrupts.hpp>).
        if (irq >= irq_lines ||
            astia::atomic_ref<bool>(lines[irq].masked).load(astia::memory_order::acquire))
            return;

        lines[irq].in_flight = true;

        if (irq_handler handler = line_handlers[irq]) {
            const bool accepted =
                line_enters[irq] == nullptr || line_enters[irq](line_guard_contexts[irq]);
            if (accepted) {
                handler();

                if (line_leaves[irq] != nullptr)
                    line_leaves[irq](line_guard_contexts[irq]);
            }
        }

        for (irq_callback* callback = lines[irq].callbacks; callback != nullptr;
             callback               = callback->next) {
            if (callback->handler != nullptr)
                callback->handler(callback->context);
        }

        lines[irq].in_flight = false;
    }

    bool register_irq_handler(u8 irq, irq_handler handler) {
        if (irq >= irq_lines || handler == nullptr || line_handlers[irq] != nullptr)
            return false;

        line_handlers[irq] = handler;
        lines[irq].claimed = true;

        return true;
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        if (irq >= irq_lines || handler == nullptr || enter == nullptr ||
            leave == nullptr)
            return false;

        if (line_handlers[irq] != nullptr)
            return false;

        line_handlers[irq]       = handler;
        line_enters[irq]         = enter;
        line_leaves[irq]         = leave;
        line_guard_contexts[irq] = context;
        lines[irq].claimed       = true;

        return true;
    }

    bool unregister_irq_handler(u8 irq) {
        if (irq >= irq_lines || lines[irq].in_flight)
            return false;

        line_handlers[irq]       = nullptr;
        line_enters[irq]         = nullptr;
        line_leaves[irq]         = nullptr;
        line_guard_contexts[irq] = nullptr;
        lines[irq].claimed       = lines[irq].callbacks != nullptr;

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (irq >= irq_lines || callback.handler == nullptr)
            return false;

        irq_callback** slot = &lines[irq].callbacks;

        while (*slot != nullptr) {
            if (*slot == &callback)
                return false;

            slot = &(*slot)->next;
        }

        callback.next      = nullptr;
        *slot              = &callback;
        lines[irq].claimed = true;

        return true;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        if (irq >= irq_lines || lines[irq].in_flight)
            return false;

        irq_callback** slot = &lines[irq].callbacks;

        while (*slot != nullptr) {
            if (*slot == &callback) {
                *slot         = callback.next;
                callback.next = nullptr;

                return true;
            }

            slot = &(*slot)->next;
        }

        return false;
    }

    bool route_gsi(u8 irq, u64 ioapic_base, u8 gsi) {
        // Malta has no IOAPIC in this stage: legacy ISA lines go through the
        // PIIX4 pair.  Report not-routed instead of pretending.
        (void) irq;
        (void) ioapic_base;
        (void) gsi;

        return false;
    }

    bool mask_irq_handler(u8 irq) {
        if (irq >= irq_lines || !lines[irq].claimed)
            return false;

        astia::atomic_ref<bool>(lines[irq].masked)
            .store(true, astia::memory_order::release);

        return true;
    }

    bool unmask_irq_handler(u8 irq) {
        if (irq >= irq_lines || !lines[irq].claimed)
            return false;

        astia::atomic_ref<bool>(lines[irq].masked)
            .store(false, astia::memory_order::release);

        return true;
    }

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        return frame == nullptr ? 0 : frame->sp;
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        frame->epc = handler;
        frame->sp  = stack;

        // EXL stays set: ERET clears it and performs the mode change.  With
        // EXL clear a KSU=user Status would switch to user mode on the next
        // kernel instruction (address error).
        frame->status =
            (frame->status & ~(mips::cp0::status_erl | mips::cp0::status_bev)) |
            mips::cp0::status_user_entry;

        frame->a0 = signo;
        frame->a1 = info;
        frame->a2 = context;
        frame->a3 = 0;

        frame->s0 = 0;
        frame->s1 = 0;
        frame->s2 = 0;
        frame->s3 = 0;
        frame->s4 = 0;
        frame->s5 = 0;
        frame->s6 = 0;
        frame->s7 = 0;

        frame->fp = 0;
        // The handler returns through $ra to the restorer trampoline.
        frame->ra = restorer;
    }

    bool register_interrupt_vector(interrupt_vector_handler handler, void* context,
                                   interrupt_vector& route) {
        (void) handler;
        (void) context;

        route = interrupt_vector{};

        return false;
    }

    bool unregister_interrupt_vector(interrupt_vector route) {
        (void) route;

        return false;
    }

    bool mask_interrupt_vector(interrupt_vector route) {
        (void) route;

        return false;
    }

    bool unmask_interrupt_vector(interrupt_vector route) {
        (void) route;

        return false;
    }

    bool interrupt_vector_message(interrupt_vector route, msi_message& message) {
        (void) route;
        (void) message;

        return false;
    }
} // namespace astia::arch
