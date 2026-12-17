#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/mips/cp0.hpp>

// Interrupt-vector registry for the MIPS64 stage.  There is no generic
// MSI/vector owner yet (Malta routes legacy ISA IRQs through the PIIX4 pair),
// so the registry is fail-closed: registration returns false and no route is
// produced.  The legacy IRQ handler path is the one that will be filled in.

namespace astia::arch {
    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        return frame == nullptr ? 0 : frame->sp;
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        frame->epc = handler;
        frame->sp  = stack;

        // Resume the handler in user mode with interrupts open.  ERET clears
        // EXL from the restored Status, so EXL/ERL/BEV are cleared here.
        frame->status = (frame->status & ~(mips::cp0::status_exl | mips::cp0::status_erl |
                                           mips::cp0::status_bev)) |
                        mips::cp0::status_ksu_user | mips::cp0::status_interrupt_enable;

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
