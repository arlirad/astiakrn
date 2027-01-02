#pragma once

#include <astia/arch/timer.hpp>
#include <astia/common.hpp>

#include <concepts>

namespace astia::arch {
    struct interrupt_frame;

    /// Stack pointer of the interrupted ring-3 context (fault path).
    u64 interrupt_stack_pointer(const interrupt_frame* frame);

    /// Redirect a faulting ring-3 context at a signal handler.
    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer);

    template <typename T>
    concept interrupt_frame_image = requires(T* frame) {
        { interrupt_stack_pointer(frame) } -> std::convertible_to<u64>;
        { interrupt_enter_signal(frame, u64{}, u64{}, u64{}, u64{}, u64{}, u64{}) };
    };

    static_assert(interrupt_frame_image<interrupt_frame>);

    /// Arm maskable-interrupt delivery on the boot CPU, provided by the
    /// selected arch (src/arch/<arch>/interrupts.cpp): install the arch's
    /// interrupt table with handlers for CPU exceptions and device IRQs, and
    /// start the periodic timer that drives the tick interrupt. On x86_64 the
    /// tick comes from the local APIC timer, calibrated against the PIT; the
    /// PIT remains as the fallback when the LAPIC is unusable.
    ///
    /// Interrupts stay *masked* on return — arming and opening the gate are
    /// deliberately separate (see cpu::interrupts()), so the caller decides
    /// when dispatch may begin.
    bool init_interrupts();

    /// Number of int3 breakpoints dispatched since init_interrupts() — a
    /// debugger bumps it, and so does the boot selftest, which uses a
    /// software int3 to prove the IDT dispatch path works before opening
    /// the hardware IRQ gate.
    u64 breakpoint_hits();

    /// User page-fault resolver, registered by the process layer: the
    /// #PF path offers it every ring-3 fault before declaring it fatal.
    /// True = the fault was repaired (a copy-on-write page was copied
    /// out or regained its write bit) and the faulting instruction
    /// re-executes; false = genuine violation, stays fatal.
    using user_fault_handler = bool (*)(u64 addr, bool write);
    bool register_user_fault_handler(user_fault_handler handler);
    using user_fault_signal_handler = bool (*)(interrupt_frame* frame, u64 addr,
                                               u64 error);
    bool register_user_fault_signal_handler(user_fault_signal_handler handler);
    void load_interrupts();

    /// Handler for one maskable device IRQ line, provided by the driver
    /// that owns the device.  Runs with the interrupt gate closed (an
    /// interrupt gate clears IF on entry), before the line is EOI'd —
    /// so the handler may complete work (post a ring completion, wake a
    /// waiter) and the next edge of its line is only acknowledged once
    /// the device has been serviced.
    using irq_handler = void (*)();

    /// Context-carrying handler: the dispatch passes the registered context
    /// straight to it, so a device object can serve its own interrupt without
    /// a per-line trampoline table.
    using irq_context_handler = void (*)(void* context);

    /// One node of the callback list attached to an interrupt line.  The
    /// owner embeds it and keeps it alive until unregister returns true.
    ///
    /// Concurrency contract for the registration family below:
    /// - Registration, unregistration, mask and unmask run in process context
    ///   on the boot CPU, never from interrupt context.
    /// - Dispatch may run concurrently on any CPU.  Implementations publish
    ///   callback links atomically and refuse unregistration while a dispatch
    ///   is in flight, so the owner retries after references drain.  The
    ///   callback storage must stay alive until unregister returns true.
    /// - A line is shared: dispatch calls every registered callback in
    ///   registration order, and the handler table entry once.
    struct irq_callback {
        irq_context_handler handler = nullptr;
        void*               context = nullptr;
        irq_callback*       next    = nullptr;
    };

    /// Guard callbacks wrapped around a module-owned IRQ handler. `enter` runs
    /// before the handler and may reject the callback; `leave` runs only when
    /// `enter` succeeded, after the handler returns, and must be
    /// non-blocking.
    using irq_callback_enter = bool (*)(void* context);
    using irq_callback_leave = void (*)(void* context);

    /// Claim a maskable IRQ line for a driver.  On x86_64 `irq` is the
    /// PIC line number (0..15), dispatched as vector pic::irq_base + irq;
    /// the timer lines (IRQ0 / the LAPIC timer vector) are reserved.
    /// One handler per line — a second claim of a taken line fails, so
    /// shared-line schemes must be built on top, not underneath.
    /// Registration does not unmask anything: the driver unmasks its
    /// own PIC line when it is ready to service (pic::unmask).
    ///
    /// Line ownership is exclusive by design (one handler plus the callback
    /// list), so there is no line refcount: a second listener registers a
    /// callback instead of sharing the claim.
    bool register_irq_handler(u8 irq, irq_handler handler);

    /// Guarded claim for a handler in module image memory: every dispatch
    /// enters through `enter` before calling `handler` and leaves through
    /// `leave` afterwards. `context` is passed to both guard callbacks.
    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context);

    /// Append a callback to the line's shared list.  Several listeners may
    /// share one line; the dispatch calls each in registration order.
    bool register_irq_callback(u8 irq, irq_callback& callback);

    /// Unlink a callback.  Refused while a dispatch is in flight, so the
    /// owner can retry once references drain.  The caller must have masked or
    /// otherwise disabled the line first: the refusal closes the window on a
    /// dispatch already running, not on one that starts during the call.
    bool unregister_irq_callback(u8 irq, irq_callback& callback);

    /// Route a legacy PCI line through the IOAPIC: program redirection entry
    /// `gsi` (masked until unmask_irq_handler) to the vector PIC dispatch
    /// uses for `irq` and mask the PIC line.  `ioapic_base` 0 selects the
    /// QEMU-compatible fallback.
    bool route_gsi(u8 irq, u64 ioapic_base, u8 gsi);

    /// Mask one claimed line at the PIC (and its routed IOAPIC entry) while
    /// keeping the claim. Safe in callback context.  Dispatch also skips a
    /// masked line, so ports whose controller cannot mask a line still gate
    /// the handler on the flag.
    bool mask_irq_handler(u8 irq);

    /// Unmask a claimed line, reopen its handler table entry, and open any
    /// routed IOAPIC entry.
    bool unmask_irq_handler(u8 irq);

    /// Clear a claimed line's handler and guard pointers. Refuses while a
    /// dispatch is in flight, so the caller can retry after references drain.
    /// The caller must have masked or otherwise disabled the line first (see
    /// unregister_irq_callback).
    bool unregister_irq_handler(u8 irq);

    struct interrupt_vector {
        u32 vector = 0;
        u32 owner  = 0;

        bool valid() const {
            return vector != 0 && owner != 0;
        }
    };

    using interrupt_vector_handler = irq_context_handler;

    bool register_interrupt_vector(interrupt_vector_handler handler, void* context,
                                   interrupt_vector& route);
    /// Release a vector route.  Refused while any dispatch is in flight; the
    /// caller must have quiesced the device that raises it first.
    bool unregister_interrupt_vector(interrupt_vector route);

    /// Mask/unmask a vector route.  These only track state: an MSI vector has
    /// no per-vector hardware mask here (the MSI capability's mask bits are
    /// not programmed), so the flag gates future dispatch only.
    bool mask_interrupt_vector(interrupt_vector route);
    bool unmask_interrupt_vector(interrupt_vector route);

    struct msi_message {
        u32 address_low  = 0;
        u32 address_high = 0;
        u32 data         = 0;
    };

    bool interrupt_vector_message(interrupt_vector route, msi_message& message);
} // namespace astia::arch
