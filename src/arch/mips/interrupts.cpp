// MIPS32 interrupt and exception-vector contract.
//
// The O32 exception vector in exception.S saves a frame and calls the C
// dispatcher supplied by the boot library.  This file installs the CP0 vector
// configuration, owns the IRQ route table the generic drivers register into,
// and provides the generic interrupt-frame entry points.
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/mips/cp0.hpp>
#include <astia/arch/platform.hpp>

#include "cpu.hpp"
#include "exception.hpp"
#include "timer.hpp"

#if defined(ASTIA_MIPS_ALLEGREX)
#include "psp_intc.hpp"

extern "C" char __mips_tlb_refill_vector[];
#endif

namespace astia::arch {
    namespace {
        constexpr usz max_irq_routes = 256;

        struct irq_route {
            irq_handler        handler   = nullptr;
            irq_callback*      callbacks = nullptr;
            irq_callback_enter enter     = nullptr;
            irq_callback_leave leave     = nullptr;
            void*              context   = nullptr;
            bool               used      = false;
            /// Set by mask_irq_handler: a dispatch must skip the line while
            /// it is set (see the contract in astia/arch/interrupts.hpp).
            bool masked = false;
            /// Set while a dispatch runs: unregistering the handler or a
            /// callback is refused instead of freeing the running one.
            bool in_flight = false;
        };

        irq_route irq_routes[max_irq_routes]{};

        user_fault_handler        user_fault_hook        = nullptr;
        user_fault_signal_handler user_fault_signal_hook = nullptr;

        u64 breakpoint_count = 0;
    } // namespace

    void dispatch_irq(u8 irq) {
        // max_irq_routes is 256, so every u8 indexes the table.
        irq_route& route = irq_routes[irq];

        if (!route.used)
            return;

        // A masked line keeps its claim but must not run its handlers.
        if (route.masked)
            return;

        route.in_flight = true;

        // The documented contract runs the handler table entry once and then
        // every registered callback in order; enter/leave guard the handler
        // only (x86_64's reference runs callbacks instead of the handler).
        if (route.handler != nullptr) {
            const bool accepted = route.enter == nullptr || route.enter(route.context);

            if (accepted) {
                route.handler();

                if (route.leave != nullptr)
                    route.leave(route.context);
            }
        }

        for (irq_callback* callback = route.callbacks; callback != nullptr;
             callback               = callback->next) {
            if (callback->handler != nullptr)
                callback->handler(callback->context);
        }

        route.in_flight = false;
    }

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        return frame == nullptr ? 0 : frame->sp;
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        frame->epc = static_cast<u32>(handler);
        frame->sp  = static_cast<u32>(stack);
        // Return to user mode: keep the saved KSU and interrupt mask, clear
        // EXL, and open interrupts.  eret only clears EXL, so IE has to be
        // set here or the handler would run with interrupts disabled, and a
        // zero status would run it in kernel mode.
        frame->status = (frame->status & ~0x2u) | 0x1u;

        frame->a0 = static_cast<u32>(signo);
        frame->a1 = static_cast<u32>(info);
        frame->a2 = static_cast<u32>(context);
        frame->a3 = 0;

        for (u32 index = 16; index <= 23; ++index) {
            reinterpret_cast<u32*>(frame)[index] = 0; // s0-s7.
        }

        frame->fp = 0;
        // The handler returns through $ra to the restorer trampoline.
        frame->ra = static_cast<u32>(restorer);
    }

    bool init_interrupts() {
        load_interrupts();

        // Arm the CP0 Compare timer.  arm_periodic opens the global gate; M1
        // keeps it closed so init steps are not preempted before the
        // scheduler exists, and kmain opens it explicitly later.
        mips::timer::arm_periodic(mips::timer::tick_interval);
        mips::cpu::nointerrupts();

        return true;
    }

#if defined(ASTIA_MIPS_ALLEGREX)
    void load_interrupts() {
        // Allegrex vectors every exception to EBase + 0, which is the refill
        // slot of exception.S.  It has no PageGrain and no Cause.IV.
        mips::cpu::write_ebase(
            static_cast<u32>(reinterpret_cast<usz>(&__mips_tlb_refill_vector)));
        mips::cpu::write_status(
            mips::exception::status_without_bev(mips::cpu::read_status()));
    }
#else
    void load_interrupts() {
        // EntryLo.XI is only writable when PageGrain.XIE is set; the write is
        // ignored on implementations without the Release 3 protection bits.
        mips::cp0::write_page_grain(mips::cp0::read_page_grain() |
                                    mips::cp0::page_grain_xie);

        // Program EBase before clearing BEV: with BEV clear the CPU vectors
        // through EBase immediately, so it must already point at the image.
        mips::cpu::write_ebase(mips::exception::kernel_exception_base);
        mips::cpu::write_cause(
            mips::exception::cause_without_iv(mips::cpu::read_cause()));
        mips::cpu::write_status(
            mips::exception::status_without_bev(mips::cpu::read_status()));
    }
#endif

    bool offer_user_fault(interrupt_frame* frame) {
        if (frame == nullptr)
            return false;

        // ExcCode carries the access type: TLB Modify and TLB Store are
        // writes, TLB Load is a read.  COW resolution needs that bit: a
        // read-only private page faulting on a write must be copied, while
        // a genuine read fault on it is a violation.
        const u32  code  = mips::exception::exception_code(frame->cause);
        const bool write = code == mips::exception::exception_code_tlb_modify ||
                           code == mips::exception::exception_code_tlb_store;

        if (user_fault_hook != nullptr && user_fault_hook(frame->badvaddr, write))
            return true;

        if (user_fault_signal_hook != nullptr &&
            user_fault_signal_hook(frame, frame->badvaddr, frame->cause))
            return true;

        return false;
    }

    u64 breakpoint_hits() {
        return breakpoint_count;
    }

    bool register_user_fault_handler(user_fault_handler handler) {
        if (handler == nullptr)
            return false;

        user_fault_hook = handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        if (handler == nullptr)
            return false;

        user_fault_signal_hook = handler;

        return true;
    }

    bool register_irq_handler(u8 irq, irq_handler handler) {
        return register_irq_handler(irq, handler, nullptr, nullptr, nullptr);
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        if (handler == nullptr || irq_routes[irq].used)
            return false;

        // The platform may install its line handler after a device has
        // already linked its callback (pci_irq registers the callback and
        // then routes the line), so only fill the handler fields: replacing
        // the whole entry would silently drop those callbacks and the
        // device interrupt would never be serviced.
        irq_route& route = irq_routes[irq];

        route.handler = handler;
        route.enter   = enter;
        route.leave   = leave;
        route.context = context;
        route.used    = true;

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (callback.handler == nullptr || callback.next != nullptr)
            return false;

        irq_callback*& head = irq_routes[irq].callbacks;
        if (head == nullptr) {
            head = &callback;

            return true;
        }

        for (irq_callback* node = head; node != nullptr; node = node->next) {
            if (node == &callback)
                return false;

            if (node->next == nullptr) {
                node->next = &callback;

                return true;
            }
        }

        return false;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        if (irq_routes[irq].in_flight)
            return false;

        irq_callback** link = &irq_routes[irq].callbacks;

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

    bool mask_irq_handler(u8 irq) {
        if (!irq_routes[irq].used)
            return false;

        irq_routes[irq].masked = true;

        // The CP0 interrupt mask is the only hardware gate on this port: a
        // pending line left enabled would re-enter the vector forever while
        // dispatch skips it.  The exception vector also clears the bit in
        // the saved frame status, so a mask taken inside a handler survives
        // the eret that restores status.
#if defined(ASTIA_MIPS_ALLEGREX)
        // Device lines sit behind the PSP interrupt controller, not in
        // Status.IM, so gate them there.
        astia::plat::psp::intc::set_enabled(irq, false);
#else
        astia::arch::mips::cp0::write_status(astia::arch::mips::cp0::read_status() &
                                             ~astia::arch::mips::cp0::status_im(irq));
#endif

        return true;
    }

    bool unmask_irq_handler(u8 irq) {
        if (!irq_routes[irq].used)
            return false;

        irq_routes[irq].masked = false;

#if defined(ASTIA_MIPS_ALLEGREX)
        astia::plat::psp::intc::set_enabled(irq, true);
#else
        astia::arch::mips::cp0::write_status(astia::arch::mips::cp0::read_status() |
                                             astia::arch::mips::cp0::status_im(irq));
#endif

        return true;
    }

    bool irq_line_masked(u8 irq) {
        return irq_routes[irq].masked;
    }

    bool unregister_irq_handler(u8 irq) {
        // The caller must have masked or otherwise disabled the line first
        // (astia/arch/interrupts.hpp); refusing while in flight only closes
        // the window on a dispatch already running.  in_flight is a plain
        // flag: EXL blocks reentrancy on this uniprocessor port, and SMP
        // needs a counted atomic set.
        if (irq_routes[irq].in_flight || !irq_routes[irq].used)
            return false;

        irq_routes[irq] = {};

        return true;
    }

    bool route_gsi(u8, u64, u8) {
        // Malta has no IOAPIC: PCI legacy INTx routing is not available.
        return false;
    }

    bool register_interrupt_vector(interrupt_vector_handler, void*,
                                   interrupt_vector& route) {
        route = {};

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

namespace astia::arch::mips::interrupts {
    void note_breakpoint() {
        ++breakpoint_count;
    }
} // namespace astia::arch::mips::interrupts
