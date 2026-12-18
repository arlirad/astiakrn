#include "interrupts.hpp"

#include <astia/arch/x86/descriptor.hpp>
#include <astia/atomic.hpp>

namespace astia::proc {
    /// src/proc/proc.cpp: exits the current thread when a signal marked it.
    /// Weak: the bring-up image links this arch library without the process
    /// layer.
    void terminate_current_if_killed() __attribute__((weak));
}

namespace astia::arch::i686::interrupts {
#ifndef ASTIA_HOST_TEST
    namespace {
        struct [[gnu::packed]] idt_entry {
            u16 offset_low;
            u16 selector;
            u8  zero;
            u8  type_attr;
            u16 offset_high;
        };

        static_assert(sizeof(idt_entry) == 8);

        struct [[gnu::packed]] idt_pointer {
            u16 limit;
            u32 base;
        };

        static_assert(sizeof(idt_pointer) == 6);

        extern "C" const u32 isr_stub_table[256];

        constexpr u16 kernel_code_selector = x86::descriptor::kernel_code_selector;
        // Present, ring 0, 32-bit interrupt gate (IF cleared on entry).
        constexpr u8 gate_type_attr = x86::descriptor::gate_32_interrupt;
        // Ring-3 callable gates: int3 (debuggers) and int 0x80 (syscalls).
        constexpr u8  user_gate_type_attr = x86::descriptor::gate_32_interrupt_user;
        constexpr u32 breakpoint_vector   = 3;
        constexpr u32 syscall_vector      = 0x80;

        alignas(8) idt_entry entries[256]{};
        idt_pointer descriptor{};
    } // namespace

    bool install() {
        for (u32 vector = 0; vector < 256; ++vector) {
            const u32 stub = isr_stub_table[vector];

            entries[vector].offset_low = static_cast<u16>(stub & 0xFFFFu);
            entries[vector].selector   = kernel_code_selector;
            entries[vector].zero       = 0;
            entries[vector].type_attr =
                (vector == breakpoint_vector || vector == syscall_vector)
                    ? user_gate_type_attr
                    : gate_type_attr;
            entries[vector].offset_high = static_cast<u16>(stub >> 16);
        }

        descriptor.limit = sizeof(entries) - 1;
        descriptor.base  = reinterpret_cast<u32>(entries);

        asm volatile("lidt %0" : : "m"(descriptor) : "memory");

        return true;
    }

    u32 idt_base() {
        return descriptor.base;
    }

    u16 idt_limit() {
        return descriptor.limit;
    }
#endif
} // namespace astia::arch::i686::interrupts

// ---- generic interrupt contract (M1) --------------------------------------
//
// The full device-IRQ subsystem from the x86_64 port, reduced to the shape
// the generic kernel links against: one binding per PIC line, an optional
// callback list, vector registration for MSI-style users, and the timer
// service driven by the PIT.  IOAPIC routing arrives with the APIC step.

#include <astia/arch/interrupts.hpp>
#include <astia/arch/platform.hpp>

#include "gdt.hpp"
#include "pic.hpp"
#include "pit.hpp"
#include "timer.hpp"

namespace astia::arch {
    namespace {
        constexpr u32 irq_lines = 16;

        constexpr u32 timer_vector = i686::interrupts::irq_vector_base;

        struct line_binding {
            irq_handler         handler         = nullptr;
            irq_context_handler context_handler = nullptr;
            void*               context         = nullptr;
            irq_callback_enter  enter           = nullptr;
            irq_callback_leave  leave           = nullptr;
            irq_callback*       callbacks       = nullptr;
            bool                masked          = true;
            u32                 in_flight       = 0;
        };

        line_binding lines[irq_lines]{};

        struct vector_binding {
            interrupt_vector_handler handler = nullptr;
            void*                    context = nullptr;
            u32                      owner   = 0;
            bool                     masked  = true;
        };

        vector_binding vectors[256]{};

        u64 breakpoints       = 0;
        u32 next_vector_owner = 1;

        /// Depth of the IRQ dispatch: unregistering a binding while its
        /// handler can still be running would free the code it runs.
        /// Atomic because a second CPU may dispatch while this one
        /// registers (the aarch64 reference uses the same counter).
        u32 irq_dispatch_depth = 0;

        [[nodiscard]] u32 dispatch_depth_value() {
            return astia::atomic_ref<u32>(irq_dispatch_depth)
                .load(astia::memory_order::acquire);
        }

        void dispatch_depth_enter() {
            (void) astia::atomic_ref<u32>(irq_dispatch_depth)
                .fetch_add(1, astia::memory_order::acq_rel);
        }

        void dispatch_depth_leave() {
            (void) astia::atomic_ref<u32>(irq_dispatch_depth)
                .fetch_sub(1, astia::memory_order::acq_rel);
        }

        user_fault_handler        page_fault_handler        = nullptr;
        user_fault_signal_handler page_fault_signal_handler = nullptr;

        constexpr u32 timer_frequency = 100;
    } // namespace

#ifndef ASTIA_HOST_TEST
    bool init_interrupts() {
        i686::gdt::install();

        if (!i686::interrupts::install())
            return false;

        i686::pic::remap();

        i686::pit::start(timer_frequency);
        i686::timer_initialize(timer_frequency);

        i686::pic::unmask(0);

        return true;
    }

    void load_interrupts() {
        (void) i686::interrupts::install();
    }

    u64 breakpoint_hits() {
        return breakpoints;
    }

    bool register_user_fault_handler(user_fault_handler handler) {
        page_fault_handler = handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        page_fault_signal_handler = handler;

        return true;
    }

#endif
    bool register_irq_handler(u8 irq, irq_handler handler) {
        if (irq >= irq_lines || handler == nullptr || lines[irq].handler != nullptr ||
            lines[irq].context_handler != nullptr)
            return false;

        lines[irq].handler = handler;

        return true;
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        if (irq >= irq_lines || handler == nullptr || lines[irq].handler != nullptr ||
            lines[irq].context_handler != nullptr)
            return false;

        lines[irq].handler = handler;
        lines[irq].enter   = enter;
        lines[irq].leave   = leave;
        lines[irq].context = context;

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (irq >= irq_lines || callback.handler == nullptr)
            return false;

        callback.next        = lines[irq].callbacks;
        lines[irq].callbacks = &callback;

        return true;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        // The depth/in-flight checks only close the window if the line can
        // no longer dispatch: the caller masks it first (pci_irq does), and
        // that contract is enforced here rather than assumed.
        if (irq >= irq_lines ||
            astia::atomic_ref<u32>(lines[irq].in_flight)
                    .load(astia::memory_order::acquire) != 0 ||
            dispatch_depth_value() != 0 ||
            !astia::atomic_ref<bool>(lines[irq].masked)
                 .load(astia::memory_order::acquire))
            return false;

        for (irq_callback** link = &lines[irq].callbacks; *link != nullptr;
             link                = &(*link)->next) {
            if (*link == &callback) {
                *link         = callback.next;
                callback.next = nullptr;

                return true;
            }
        }

        return false;
    }

    bool route_gsi(u8 irq, u64 ioapic_base, u8 gsi) {
        // M3: program the IOAPIC redirection entry.  Until then the PIC
        // line is the only route.
        (void) irq;
        (void) ioapic_base;
        (void) gsi;

        return false;
    }

    bool mask_irq_handler(u8 irq) {
        if (irq >= irq_lines)
            return false;

        astia::atomic_ref<bool>(lines[irq].masked)
            .store(true, astia::memory_order::release);

        i686::pic::mask(irq);

        return true;
    }

    bool unmask_irq_handler(u8 irq) {
        if (irq >= irq_lines)
            return false;

        astia::atomic_ref<bool>(lines[irq].masked)
            .store(false, astia::memory_order::release);

        i686::pic::unmask(irq);

        return true;
    }

    bool unregister_irq_handler(u8 irq) {
        // As in unregister_irq_callback: a masked line is the contract.
        if (irq >= irq_lines ||
            astia::atomic_ref<u32>(lines[irq].in_flight)
                    .load(astia::memory_order::acquire) != 0 ||
            dispatch_depth_value() != 0 ||
            !astia::atomic_ref<bool>(lines[irq].masked)
                 .load(astia::memory_order::acquire))
            return false;

        lines[irq].handler         = nullptr;
        lines[irq].context_handler = nullptr;
        lines[irq].context         = nullptr;
        lines[irq].enter           = nullptr;
        lines[irq].leave           = nullptr;

        return true;
    }

    bool register_interrupt_vector(interrupt_vector_handler handler, void* context,
                                   interrupt_vector& route) {
        if (handler == nullptr)
            return false;

        for (u32 vector = 0x30; vector < 0xFE; ++vector) {
            if (vectors[vector].owner != 0)
                continue;

            vectors[vector].handler = handler;
            vectors[vector].context = context;
            vectors[vector].owner   = next_vector_owner++;
            vectors[vector].masked  = false;

            route.vector = vector;
            route.owner  = vectors[vector].owner;

            return true;
        }

        return false;
    }

    bool unregister_interrupt_vector(interrupt_vector route) {
        if (route.vector >= 256 || vectors[route.vector].owner != route.owner ||
            dispatch_depth_value() != 0)
            return false;

        vectors[route.vector] = {};

        return true;
    }

    bool mask_interrupt_vector(interrupt_vector route) {
        if (route.vector >= 256 || vectors[route.vector].owner != route.owner)
            return false;

        vectors[route.vector].masked = true;

        return true;
    }

    bool unmask_interrupt_vector(interrupt_vector route) {
        if (route.vector >= 256 || vectors[route.vector].owner != route.owner)
            return false;

        vectors[route.vector].masked = false;

        return true;
    }

    bool interrupt_vector_message(interrupt_vector route, msi_message& message) {
        if (route.vector >= 256 || vectors[route.vector].owner != route.owner)
            return false;

        // Traditional MSI encoding on x86: 0xFEE00000 | dest << 12 in the
        // address, the vector in the data word.
        message.address_low  = 0xFEE00000u;
        message.address_high = 0;
        message.data         = route.vector;

        return true;
    }

#ifndef ASTIA_HOST_TEST
    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        if (frame == nullptr)
            return 0;

        // A ring-3 trap/exception has the interrupted SS:ESP pair on the
        // frame; the pushal esp slot is the ring-0 entry stack there.  A
        // kernel-mode frame has no SS:ESP and the slot is all we have.
        return (frame->cs & 3u) != 0 ? frame->esp_user : frame->esp;
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        frame->eip = static_cast<u32>(handler);
        // iret loads EFLAGS straight from the frame: drop every privileged
        // bit (IOPL, NT, VM, RF) and enable interrupts for the handler.
        frame->eflags = (frame->eflags & ~(u32{0x3000} | u32{0x4000} | u32{0x10000} |
                                           u32{0x20000} | u32{0x100} | u32{0x400})) |
                        u32{0x200};

        // A kernel-mode trap has no SS:ESP pair to resume the handler on;
        // keep the old pushal-slot behavior and skip the cdecl block.
        if ((frame->cs & 3u) == 0) {
            frame->esp = static_cast<u32>(stack);

            return;
        }

        // i386 cdecl handler entry, at `stack` (context - reserve):
        //   [esp] restorer, [esp+4] signo, [esp+8] info, [esp+12] context.
        // The generic delivery validated this user span and placed the
        // saved context right above it (signal_context.h documents the
        // restorer contract).  No SMAP on this port: the user stack is
        // directly addressable from ring 0.
        auto* slots = reinterpret_cast<volatile u32*>(static_cast<usz>(stack));

        slots[0] = static_cast<u32>(restorer);
        slots[1] = static_cast<u32>(signo);
        slots[2] = static_cast<u32>(info);
        slots[3] = static_cast<u32>(context);

        // %ebx carries the context to the libc trampoline's SYS_SIGRETURN
        // (callee-saved across the handler); sigreturn restores the
        // interrupted value.
        frame->ebx = static_cast<u32>(context);

        // iret takes the ring-3 stack from the SS:ESP pair, not the pushal
        // slot (which popal discards).
        frame->esp_user = static_cast<u32>(stack);
    }

    extern "C" void astia_i686_interrupt_user_return(interrupt_frame* frame) {
        // The exception path queues a fatal signal's termination but has no
        // syscall exit hook to run it (issue #407): returning to ring 3 would
        // retry the faulting instruction forever.  Terminate here instead,
        // exactly like the x86_64 reference's astia_interrupt_user_return.
        if (frame != nullptr && (frame->cs & 3u) != 0 &&
            astia::proc::terminate_current_if_killed != nullptr)
            astia::proc::terminate_current_if_killed();
    }
#endif
} // namespace astia::arch

namespace astia::arch::i686::interrupts {
    u64& breakpoint_count() {
        return breakpoints;
    }

#ifndef ASTIA_HOST_TEST
    bool handle_page_fault(interrupt_frame* frame) {
        if (frame == nullptr)
            return false;

        // CR2 holds the faulting linear address - what the process-layer
        // resolver (stack growth, copy-on-write) needs, not the EIP.
        u32 cr2 = 0;

        asm volatile("movl %%cr2, %0" : "=r"(cr2));

        // Repair first; only a fault that cannot be repaired becomes a
        // signal (same order as the x86_64 reference).
        if (page_fault_handler != nullptr &&
            page_fault_handler(cr2, (frame->error & 0x2u) != 0))
            return true;

        // Only a ring-3 fault belongs to the process's signal machinery: a
        // kernel fault must never be turned into a user handler entry.
        if ((frame->cs & 3u) != 0 && page_fault_signal_handler != nullptr &&
            page_fault_signal_handler(frame, cr2, frame->error))
            return true;

        return false;
    }

#endif
    void service_irq(u32 vector) {
        dispatch_depth_enter();

        const u32 line = vector - irq_vector_base;

        if (vector == timer_vector) {
            i686::timer_tick(false);
        }
        else if (line < irq_lines) {
            auto& binding = lines[line];

            (void) astia::atomic_ref<u32>(binding.in_flight)
                .fetch_add(1, astia::memory_order::acq_rel);

            // Same atomic object as mask_irq_handler/unmask_irq_handler: a
            // plain read here would be a mixed atomic/non-atomic access.
            const bool masked = astia::atomic_ref<bool>(binding.masked)
                                    .load(astia::memory_order::acquire);

            // A masked line keeps its claim (in_flight above) but runs
            // nothing - enter included, so enter/leave stay paired.
            if (!masked) {
                bool entered = true;

                if (binding.enter != nullptr)
                    entered = binding.enter(binding.context);

                if (entered) {
                    if (binding.handler != nullptr)
                        binding.handler();

                    if (binding.context_handler != nullptr)
                        binding.context_handler(binding.context);

                    for (irq_callback* callback = binding.callbacks; callback != nullptr;
                         callback               = callback->next) {
                        callback->handler(callback->context);
                    }

                    if (binding.leave != nullptr)
                        binding.leave(binding.context);
                }
            }

            (void) astia::atomic_ref<u32>(binding.in_flight)
                .fetch_sub(1, astia::memory_order::acq_rel);
        }

        i686::pic::eoi(vector);

        dispatch_depth_leave();
    }
} // namespace astia::arch::i686::interrupts
