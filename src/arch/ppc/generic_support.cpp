// ppc32 contract implementations that are not part of the CPU/context core:
// IRQ routing bookkeeping, signal/syscall image marshalling, entropy, and
// port I/O.  PCI configuration space and INTx live in pci.cpp/mpic.cpp.
//
// The entropy source, wall clock and user-mode entry are not wired on
// ppce500 yet; each stub below says so by refusing instead of pretending.
#include <astia/arch/entropy.hpp>
#include <astia/arch/exception_frame.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/io.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/arch/ppc/entropy.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/dbg/panic_report.hpp>

#include "cpu.hpp"
#include "mpic.hpp"
#include "signal_image.hpp"
#include "timer.hpp"
#include "user_image.hpp"

namespace astia::proc {
    /// src/proc/proc.cpp: exits the current thread when a signal marked it.
    /// Weak: the bring-up image links this arch library without the process
    /// layer.
    void terminate_current_if_killed() __attribute__((weak));
}

namespace astia::arch {
    namespace {
        // The full u8 line namespace: MPIC sources reach 195, so a 64-line
        // table would silently refuse every source above it.
        constexpr usz max_irq_routes = 256;

        /// One interrupt line's claim plus its shared callback list.  The
        /// fields are protected by irq_lock; the callback links are walked
        /// without it, which unregister may only do once in_flight is zero.
        struct irq_route {
            irq_handler        handler   = nullptr;
            irq_callback*      callbacks = nullptr;
            irq_callback_enter enter     = nullptr;
            irq_callback_leave leave     = nullptr;
            void*              context   = nullptr;
            /// Nesting count of mask requests: the controller line is
            /// disabled on 0 -> 1 and re-enabled on 1 -> 0.
            u32  masks     = 0;
            u32  in_flight = 0;
            bool used      = false;
        };

        irq_route irq_routes[max_irq_routes]{};

        /// Serialises the line table.  Interrupt-safe: dispatch runs from the
        /// external-input handler, registration from process context.
        core::spinlock irq_lock;

        irq_route* route_for(u8 irq) {
            const usz index = irq;

            return index < max_irq_routes ? &irq_routes[index] : nullptr;
        }

        // Saved signal context handed to a handler and back through
        // sigreturn.  `image` is the 39-word syscall_return layout the entry
        // restores; the trailing fields describe what restoring it implies.
        // `fp` is the versioned FPR extension after that frozen prefix.
        struct signal_context {
            ppc::user_image       image;
            u32                   blocked;
            u32                   flags; // bit 0: alt stack, bit 1: fault
            u32                   fault_srr0;
            astia_ppc_signal_fp_t fp;
        };

        static_assert(sizeof(signal_context) <= max_signal_context_bytes);
        static_assert(sizeof(signal_context) == sizeof(astia_ppc_signal_context_v2_t));
        static_assert(sizeof(signal_context) == syscall_return::bytes + 3 * sizeof(u32) +
                                                    sizeof(astia_ppc_signal_fp_t));
        static_assert(__builtin_offsetof(ppc::user_image, tp) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, tp));
        static_assert(__builtin_offsetof(ppc::user_image, resume) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, r0));
        static_assert(__builtin_offsetof(ppc::user_image, resume) +
                          sizeof(resume_registers) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, blocked));
        static_assert(__builtin_offsetof(ppc::user_image, resume.r0) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, r0));
        static_assert(__builtin_offsetof(ppc::user_image, resume.r2) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, r2));
        static_assert(__builtin_offsetof(ppc::user_image, resume.r9) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, r9));
        static_assert(__builtin_offsetof(ppc::user_image, resume.r12) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, r12));
        static_assert(__builtin_offsetof(ppc::user_image, resume.xer) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, xer));
        static_assert(__builtin_offsetof(ppc::user_image, resume.ctr) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, ctr));
        static_assert(__builtin_offsetof(signal_context, blocked) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, blocked));
        static_assert(__builtin_offsetof(signal_context, flags) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, flags));
        static_assert(__builtin_offsetof(signal_context, fault_srr0) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, fault_srr0));

        // The C ABI a signal handler owns, pinned word by word.
        // restore_signal() copies exactly syscall_return::bytes out of it, so
        // words 0..38 are the syscall image and `blocked` must stay at word
        // 39.  Word 30 is tp (r13), word 31 r0: a66e880b fixed a restore that
        // read the blocked mask as the thread pointer after tp was appended,
        // and b2e38d7a grew the image 31 -> 39 words (r0, r2, r9..r12, XER,
        // CTR).  Both the size and the positions are ABI.
        static_assert(sizeof(astia_ppc_signal_context_t) == 168);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, mode) == 0);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, gpr) == 4);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, gpr[5]) == 24);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, srr0) == 28);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, srr1) == 32);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, sp) == 36);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, callee) == 40);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, callee[17]) == 108);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, lr) == 112);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, cr) == 116);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, tp) == 120);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, r0) == 124);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, r2) == 128);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, r9) == 132);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, r10) == 136);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, r11) == 140);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, r12) == 144);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, xer) == 148);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, ctr) == 152);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, blocked) == 156);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, flags) == 160);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_t, fault_srr0) == 164);

        // The FP tail is a versioned extension after the frozen base: the 39
        // image words and the three bookkeeping words keep their positions,
        // and fpr[] starts at 168 (8-byte aligned for stfd/lfd).  context.S
        // moves fpr[] as doublewords and reads the version word at 256.
        static_assert(sizeof(astia_ppc_signal_fp_t) == 264);
        static_assert(__builtin_offsetof(astia_ppc_signal_fp_t, fpr) == 0);
        static_assert(__builtin_offsetof(astia_ppc_signal_fp_t, fpr[31]) == 248);
        static_assert(__builtin_offsetof(astia_ppc_signal_fp_t, version) == 256);
        static_assert(__builtin_offsetof(astia_ppc_signal_fp_t, fpscr) == 260);
        static_assert(__builtin_offsetof(astia_ppc_signal_context_v2_t, fp) == 168);
        static_assert(sizeof(astia_ppc_signal_context_v2_t) == 432);
        static_assert(__builtin_offsetof(signal_context, fp) ==
                      __builtin_offsetof(astia_ppc_signal_context_v2_t, fp));

        constexpr u32 signal_context_alt_stack = 1u << 0;
        constexpr u32 signal_context_fault     = 1u << 1;
    } // namespace

    // ---- IRQ routing -----------------------------------------------------

    bool register_irq_handler(u8 irq, irq_handler handler) {
        return register_irq_handler(irq, handler, nullptr, nullptr, nullptr);
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        irq_route* route = route_for(irq);

        if (route == nullptr || handler == nullptr)
            return false;

        astia::arch::interrupt_spinlock_guard guard(irq_lock);

        if (route->used)
            return false;

        // Claiming the line installs the handler; callbacks may already be
        // linked to it (PCI INTx registers its callback before it routes),
        // so only the owner fields change.
        route->used    = true;
        route->handler = handler;
        route->enter   = enter;
        route->leave   = leave;
        route->context = context;

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        irq_route* route = route_for(irq);

        if (route == nullptr || callback.handler == nullptr || callback.next != nullptr)
            return false;

        astia::arch::interrupt_spinlock_guard guard(irq_lock);

        irq_callback*& head = route->callbacks;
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
        irq_route* route = route_for(irq);
        if (route == nullptr)
            return false;

        astia::arch::interrupt_spinlock_guard guard(irq_lock);

        // The line must be masked and no dispatch may be walking the list:
        // unlinking under a running callback would free it while it runs.
        if (route->masks == 0 || route->in_flight != 0)
            return false;

        irq_callback** link = &route->callbacks;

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
        irq_route* route = route_for(irq);
        if (route == nullptr)
            return false;

        bool disable = false;

        {
            astia::arch::interrupt_spinlock_guard guard(irq_lock);

            if (!route->used && route->callbacks == nullptr)
                return false;

            ++route->masks;

            disable = route->masks == 1;
        }

        // Quiet the controller on the first mask only: a still-asserted
        // level line must stop reaching the CPU while its listeners go away.
        // A controller that cannot mask the source is a real failure: the
        // caller must not believe the line is quiet.
        if (disable)
            return ppc::mpic::set_enabled(irq, false);

        return true;
    }

    bool unmask_irq_handler(u8 irq) {
        irq_route* route = route_for(irq);
        if (route == nullptr)
            return false;

        bool enable = false;

        {
            astia::arch::interrupt_spinlock_guard guard(irq_lock);

            if (!route->used && route->callbacks == nullptr)
                return false;

            if (route->masks != 0)
                --route->masks;

            enable = route->masks == 0;
        }

        // The last unmask reopens the line; a level line that stayed
        // asserted fires again once its listeners are reachable.  Report the
        // controller's answer so attach can unwind instead of pretending the
        // source is open.
        if (enable)
            return ppc::mpic::set_enabled(irq, true);

        return true;
    }

    bool unregister_irq_handler(u8 irq) {
        irq_route* route = route_for(irq);
        if (route == nullptr)
            return false;

        astia::arch::interrupt_spinlock_guard guard(irq_lock);

        // A callback still linked to the line is not ours to drop, and an
        // in-flight dispatch still reads the route.
        if (!route->used || route->in_flight != 0 || route->callbacks != nullptr)
            return false;

        route->handler = nullptr;
        route->enter   = nullptr;
        route->leave   = nullptr;
        route->context = nullptr;
        route->used    = false;

        return true;
    }

    bool dispatch_irq_handler(u8 irq) {
        irq_route* route = route_for(irq);
        if (route == nullptr)
            return false;

        irq_handler        handler = nullptr;
        irq_callback_enter enter   = nullptr;
        irq_callback_leave leave   = nullptr;
        void*              context = nullptr;

        {
            astia::arch::interrupt_spinlock_guard guard(irq_lock);

            if (route->masks != 0 || (!route->used && route->callbacks == nullptr))
                return false;

            // Account the dispatch under the lock unregister checks, so no
            // unlink can start between this check and the walk below.
            ++route->in_flight;

            handler = route->handler;
            enter   = route->enter;
            leave   = route->leave;
            context = route->context;
        }

        bool entered = true;

        if (enter != nullptr)
            entered = enter(context);

        if (entered) {
            if (handler != nullptr)
                handler();

            for (irq_callback* callback = route->callbacks; callback != nullptr;
                 callback               = callback->next) {
                if (callback->handler != nullptr)
                    callback->handler(callback->context);
            }

            if (leave != nullptr)
                leave(context);
        }

        {
            astia::arch::interrupt_spinlock_guard guard(irq_lock);

            if (route->in_flight != 0)
                --route->in_flight;
        }

        return entered;
    }

    bool route_gsi(u8, u64, u8) {
        // No IOAPIC on e500: legacy PCI INTx goes through the MPIC backend.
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

    // ---- Interrupt frame -------------------------------------------------

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        return frame == nullptr ? 0 : frame->interrupted_stack;
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        // srr1 is deliberately left alone: it is the complete interrupted MSR
        // (Book E saves it in SRR1), and this path is only reached for a
        // problem-state fault (dispatch_user_fault checks MSR[PR]).  The rfi
        // therefore returns the handler to user mode with the interrupted
        // context's own EE/IS/DS.  A syscall-exit delivery has no such frame,
        // so enter_signal() composes the equivalent image there.
        frame->srr0              = static_cast<u32>(handler);
        frame->interrupted_stack = ppc::signal_entry_stack(static_cast<u32>(stack));
        frame->gpr[3]            = static_cast<u32>(signo);
        frame->gpr[4]            = static_cast<u32>(info);
        frame->gpr[5]            = static_cast<u32>(context);
        frame->lr                = static_cast<u32>(restorer);
    }

    // ---- Signal and syscall images --------------------------------------

    usz signal_context_bytes() {
        return sizeof(signal_context);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<signal_context*>(storage);

        out = {};

        out.image.mode = image.raw_.mode;

        for (u32 index = 0; index < 6; ++index) {
            out.image.gpr[index] = image.raw_.gpr[index];
        }

        out.image.gpr[0] = static_cast<u32>(result);
        out.image.srr0   = image.raw_.srr0;
        out.image.srr1   = image.raw_.srr1;
        out.image.sp     = image.raw_.sp;

        for (u32 index = 0; index < 18; ++index) {
            out.image.callee[index] = image.raw_.callee[index];
        }

        out.image.lr     = image.raw_.lr;
        out.image.cr     = image.raw_.cr;
        out.image.tp     = image.raw_.tp;
        out.image.resume = image.raw_.resume;
        out.blocked      = blocked;
        out.flags        = alt_stack ? signal_context_alt_stack : 0;
        out.fault_srr0   = image.raw_.srr0;

        // The handler runs on the same FPR file, so the interrupted image
        // must ride with the context or handler FP writes clobber it.  The
        // helper executes nothing unless srr1 carries MSR[FP]; on e500v2 the
        // user allowlist keeps that bit clear, so the tail stays zero.
        astia_ppc_capture_signal_fp(&out.fp, out.image.srr1);
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<signal_context*>(storage);

        out = {};

        out.image.mode = static_cast<u32>(return_mode::ordinary);

        for (u32 index = 0; index < 6; ++index) {
            out.image.gpr[index] = frame.gpr[index + 3];
        }

        out.image.srr0       = frame.srr0;
        out.image.srr1       = frame.srr1;
        out.image.sp         = frame.interrupted_stack;
        out.image.lr         = frame.lr;
        out.image.cr         = frame.cr;
        out.image.tp         = frame.tp;
        out.image.resume.r0  = frame.gpr[0];
        out.image.resume.r2  = frame.gpr[2];
        out.image.resume.r9  = frame.gpr[9];
        out.image.resume.r10 = frame.gpr[10];
        out.image.resume.r11 = frame.gpr[11];
        out.image.resume.r12 = frame.gpr[12];
        out.image.resume.xer = frame.xer;
        out.image.resume.ctr = frame.ctr;
        out.blocked          = blocked;
        out.flags = signal_context_fault | (alt_stack ? signal_context_alt_stack : 0);
        out.fault_srr0 = frame.srr0;

        astia_ppc_capture_signal_fp(&out.fp, out.image.srr1);
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& saved = *static_cast<const signal_context*>(storage);
        const auto& image = saved.image;

        // The mode word describes the image the handler was entered from,
        // not the operation being performed: a syscall-exit delivery saves
        // the interrupted syscall image (ordinary), a fault saves ordinary,
        // and a signal delivered on top of a restored image saves sigreturn.
        // restore_signal() overwrites it with sigreturn before the return
        // path reads it, so this only rejects values no capture produces.
        if (image.mode > static_cast<u32>(return_mode::sigreturn))
            return state;

        // srr1 is the MSR the rfi loads wholesale.  Validate it against the
        // port's fixed user-image allowlist (PR/IS/DS/EE required, RI
        // optional), not against the live kernel MSR: a forged image must be
        // judged by what user code may run with, not by what the kernel
        // happened to have set when sigreturn ran.  Any other bit (MSR[IP],
        // [WE], [CE], [ME], [DE], little-endian, transactional state,
        // reserved, ...) would change the execution environment behind the
        // kernel's back, and PR=0 alone would resume in supervisor state.
        //
        // srr0 and sp are the resumed NIP and stack pointer: both must be
        // aligned addresses inside the user layout window, which separates
        // user mappings from the kernel identity window at low addresses and
        // CCSR at the top of this unified-address-space port.
        const ppc::restore_image restored{image.srr0, image.srr1, image.sp};

        if (!ppc::restorable_image(restored))
            return state;

        // The FP tail is handler-writable user memory.  It is accepted only
        // when it agrees with the image it would resume: an unknown version,
        // or a version/MSR mismatch, would install an FPR file the resumed
        // thread cannot use (or discard one it can) - reject the whole image
        // instead of silently dropping the state.
        if (!ppc::fp_image_consistent(saved.fp.version, image.srr1))
            return state;

        state.valid     = true;
        state.faults    = (saved.flags & signal_context_fault) != 0;
        state.blocked   = saved.blocked;
        state.alt_stack = (saved.flags & signal_context_alt_stack) != 0;

        return state;
    }

    void syscall_entry_capture(syscall_return& image, const u64* args, u64 srr0, u64 srr1,
                               u64 sp, const u64* callee, u64 lr, u64 cr,
                               resume_registers resume) {
        auto& out = image.raw_;

        out.mode = static_cast<u32>(return_mode::ordinary);

        for (u32 index = 0; index < 6; ++index) {
            out.gpr[index] = static_cast<u32>(args[index]);
        }

        out.srr0 = static_cast<u32>(srr0);
        out.srr1 = static_cast<u32>(srr1);
        out.sp   = static_cast<u32>(sp);

        for (u32 index = 0; index < 18; ++index) {
            out.callee[index] = static_cast<u32>(callee[index]);
        }

        out.lr     = static_cast<u32>(lr);
        out.cr     = static_cast<u32>(cr);
        out.resume = resume;
    }

    void syscall_entry_return(syscall_return& image, u64* args, u64& srr0, u64& srr1,
                              u64& sp, u64* callee, u64& lr, u64& cr,
                              resume_registers& resume, i64 result) {
        const return_mode mode = image.mode();

        if (mode == return_mode::ordinary) {
            args[0] = static_cast<u64>(result);

            for (u32 index = 1; index < 6; ++index) {
                args[index] = image.raw_.gpr[index];
            }
        }
        else {
            for (u32 index = 1; index < 6; ++index) {
                args[index] = image.raw_.gpr[index];
            }

            args[0] = mode == return_mode::signal ? image.raw_.gpr[0]
                                                  : static_cast<u64>(result);
        }

        for (u32 index = 0; index < 18; ++index) {
            callee[index] = image.raw_.callee[index];
        }

        srr0   = image.raw_.srr0;
        srr1   = image.raw_.srr1;
        sp     = image.raw_.sp;
        lr     = image.raw_.lr;
        cr     = image.raw_.cr;
        resume = image.raw_.resume;
    }

    // ---- System call vector glue ----------------------------------------

    /// Register image saved by ppc_vector_8 in vectors.S.  The offsets are
    /// mirrored by the SYSCALL_* constants there.  `link` is the ABI linkage
    /// area a callee writes into (back chain and its caller's LR save), so
    /// the frame's own fields start after it.  r0 is the syscall number at
    /// entry; r2, r9..r12, XER and CTR are the rest of the caller-visible
    /// state the return path reapplies, so a sigreturn can resume it.
    struct ppc_syscall_frame {
        u32 link[2]; ///< 0 back chain, 4 callee LR save.
        u32 sp;
        u32 nr;
        u32 srr0;
        u32 srr1;
        u32 cr;
        u32 lr;
        u32 args[6];    ///< r3..r8.
        u32 callee[18]; ///< r14..r31.
        u32 ctr;
        u32 gpr13; ///< ppc32 thread pointer (TLS).
        u32 gpr0;
        u32 gpr2; ///< compiler TLS base.
        u32 gpr9;
        u32 gpr10;
        u32 gpr11;
        u32 gpr12;
        u32 xer;
        u32 pad[3]; ///< Keeps the frame 16-byte aligned.
    };

    // Mirror of the IVOR8 frame in vectors.S (its SYSCALL_* .set values): the
    // vector pushes SYSCALL_FRAME_SIZE at r1 and every stw/lwz addresses these
    // words by literal offset.  The glue maps args -> image.gpr, callee ->
    // image.callee and ctr/r13/r0/r2/r9..r12/xer -> image.resume; the image
    // order is not the frame order.
    static_assert(sizeof(ppc_syscall_frame) == 176);
    static_assert(__builtin_offsetof(ppc_syscall_frame, link[0]) == 0);
    static_assert(__builtin_offsetof(ppc_syscall_frame, link[1]) == 4);
    static_assert(__builtin_offsetof(ppc_syscall_frame, sp) == 8);
    static_assert(__builtin_offsetof(ppc_syscall_frame, nr) == 12);
    static_assert(__builtin_offsetof(ppc_syscall_frame, srr0) == 16);
    static_assert(__builtin_offsetof(ppc_syscall_frame, srr1) == 20);
    static_assert(__builtin_offsetof(ppc_syscall_frame, cr) == 24);
    static_assert(__builtin_offsetof(ppc_syscall_frame, lr) == 28);
    static_assert(__builtin_offsetof(ppc_syscall_frame, args) == 32);
    static_assert(__builtin_offsetof(ppc_syscall_frame, args[5]) == 52);
    static_assert(__builtin_offsetof(ppc_syscall_frame, callee) == 56);
    static_assert(__builtin_offsetof(ppc_syscall_frame, callee[17]) == 124);
    static_assert(__builtin_offsetof(ppc_syscall_frame, ctr) == 128);
    static_assert(__builtin_offsetof(ppc_syscall_frame, gpr13) == 132);
    static_assert(__builtin_offsetof(ppc_syscall_frame, gpr0) == 136);
    static_assert(__builtin_offsetof(ppc_syscall_frame, gpr2) == 140);
    static_assert(__builtin_offsetof(ppc_syscall_frame, gpr9) == 144);
    static_assert(__builtin_offsetof(ppc_syscall_frame, gpr10) == 148);
    static_assert(__builtin_offsetof(ppc_syscall_frame, gpr11) == 152);
    static_assert(__builtin_offsetof(ppc_syscall_frame, gpr12) == 156);
    static_assert(__builtin_offsetof(ppc_syscall_frame, xer) == 160);
    static_assert(__builtin_offsetof(ppc_syscall_frame, pad) == 164);

    extern "C" i64 astia_syscall_dispatch(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4,
                                          u64 a5, syscall_return* image)
        __attribute__((weak));
    extern "C" void astia_reschedule_if_needed() __attribute__((weak));

    extern "C" void ppc_syscall_entry(ppc_syscall_frame* frame) {
        if (frame == nullptr)
            return;

        // The ppc32 ABI carries one 32-bit GPR per kernel long, and a 32-bit
        // two's-complement value is the only encoding a signed argument
        // (offset, length, fd, status) has.  Sign-extend each register into
        // the u64 dispatch so a negative value stays negative instead of
        // turning into a large positive one: every valid user address is
        // below the 2 GiB user limit, so sign extension is the identity for
        // pointers, and lengths that fit the address space; unsigned 32-bit
        // handler parameters truncate back to the same bits.
        u64 args[6];

        for (u32 index = 0; index < 6; ++index) {
            args[index] =
                static_cast<u64>(static_cast<i64>(static_cast<i32>(frame->args[index])));
        }

        u64 callee[18] = {frame->callee[0],  frame->callee[1],  frame->callee[2],
                          frame->callee[3],  frame->callee[4],  frame->callee[5],
                          frame->callee[6],  frame->callee[7],  frame->callee[8],
                          frame->callee[9],  frame->callee[10], frame->callee[11],
                          frame->callee[12], frame->callee[13], frame->callee[14],
                          frame->callee[15], frame->callee[16], frame->callee[17]};

        u64 srr0 = frame->srr0;
        u64 srr1 = frame->srr1;
        u64 sp   = frame->sp;
        u64 lr   = frame->lr;
        u64 cr   = frame->cr;

        resume_registers resume{frame->gpr0,  frame->gpr2,  frame->gpr9, frame->gpr10,
                                frame->gpr11, frame->gpr12, frame->xer,  frame->ctr};

        syscall_return image{};

        syscall_entry_capture(image, args, srr0, srr1, sp, callee, lr, cr, resume);
        image.capture_thread_pointer(*frame);

        const i64 result =
            astia_syscall_dispatch == nullptr
                ? static_cast<i64>(-38) // -ENOSYS: no syscall layer in this image
                : astia_syscall_dispatch(frame->nr, args[0], args[1], args[2], args[3],
                                         args[4], args[5], &image);

        // A blocking syscall may have asked for a reschedule while it ran.
        // Switch only at this boundary, never inside interrupt dispatch.
        if (astia_reschedule_if_needed != nullptr)
            astia_reschedule_if_needed();

        syscall_entry_return(image, args, srr0, srr1, sp, callee, lr, cr, resume, result);
        image.apply_thread_pointer(*frame);

        for (u32 index = 0; index < 6; ++index) {
            frame->args[index] = static_cast<u32>(args[index]);
        }

        for (u32 index = 0; index < 18; ++index) {
            frame->callee[index] = static_cast<u32>(callee[index]);
        }

        frame->srr0 = static_cast<u32>(srr0);
        frame->srr1 = static_cast<u32>(srr1);
        frame->sp   = static_cast<u32>(sp);
        frame->lr   = static_cast<u32>(lr);
        frame->cr   = static_cast<u32>(cr);

        frame->gpr0  = resume.r0;
        frame->gpr2  = resume.r2;
        frame->gpr9  = resume.r9;
        frame->gpr10 = resume.r10;
        frame->gpr11 = resume.r11;
        frame->gpr12 = resume.r12;
        frame->xer   = resume.xer;
        frame->ctr   = resume.ctr;
    }

    /// Exception return boundary, called from ppc_exception_common after the
    /// dispatcher.  A fault delivered as a fatal signal marks the thread for
    /// kill without unwinding, so the exit happens here; then a reschedule
    /// requested during dispatch (timer tick, wake) takes its one safe switch
    /// point.  Either may switch away, and this thread resumes afterwards.
    extern "C" void ppc_exception_epilogue() {
        if (astia::proc::terminate_current_if_killed != nullptr)
            astia::proc::terminate_current_if_killed();

        if (astia_reschedule_if_needed != nullptr)
            astia_reschedule_if_needed();
    }

    // ---- Entropy ---------------------------------------------------------

    namespace {
        // The FDT /chosen/rng-seed, handed over once by the boot stage.
        // Entropy gathering runs on first use, after the install; without a
        // seed the CSPRNG stays unseeded and callers get EAGAIN rather than
        // predictable bytes.
        constexpr u32 boot_seed_words = 8;

        u64 boot_seed[boot_seed_words]{};
        u32 boot_seed_count = 0;

        /// Guards the seed words and the count: hardware_random() consumes
        /// them on first use from any context, and install_boot_random_seed()
        /// may run beside it on an SMP port.
        core::spinlock boot_seed_lock;

        /// Wipe seed slots through a volatile pointer so the stores are not
        /// dead-store eliminated.
        void wipe_seed(u32 from) {
            for (u32 index = from; index < boot_seed_words; ++index) {
                volatile u64* slot = &boot_seed[index];

                *slot = 0;
            }
        }
    } // namespace

    u32 hardware_random(u64* words, u32 capacity) {
        if (words == nullptr || capacity == 0)
            return 0;

        astia::arch::interrupt_spinlock_guard guard(boot_seed_lock);

        const u32 count = boot_seed_count < capacity ? boot_seed_count : capacity;

        for (u32 index = 0; index < count; ++index) {
            words[index] = boot_seed[index];
        }

        // Keep the seed words the caller had no room for: they are still
        // unguessable, so only the consumed ones leave the buffer.
        const u32 remaining = boot_seed_count - count;

        for (u32 index = 0; index < remaining; ++index) {
            boot_seed[index] = boot_seed[index + count];
        }

        wipe_seed(remaining);

        boot_seed_count = remaining;

        // Without a loader seed the port has no unmodellable source: the
        // timebase and timer ticks are already mixed as weak material by
        // crypto::gather(), and the entropy contract forbids promoting
        // jitter to strong.  Reporting nothing keeps the pool unseeded
        // (EAGAIN) instead of minting predictable keys.
        return count;
    }

    u64 cycle_counter() {
        return ppc::timer::timebase();
    }

    bool wall_clock(u64&) {
        return false;
    }

    bool set_wall_clock(u64) {
        return false;
    }

    // ---- PCI config space ------------------------------------------------
    //
    // The ppce500 host bridge implements the contract in pci.cpp: indirect
    // CF8/CFC registers in CCSR, programmed from the device tree at boot.

    // ---- Port I/O --------------------------------------------------------

    // e500 has no x86-style port space.  The ppce500 16550 is driven through
    // the callback pio_bus in plat/ppc-e500 instead; this arch-level default
    // reports an absent device.
    u8 pio::read8(u16) {
        return 0xff;
    }

    u16 pio::read16(u16) {
        return 0xffff;
    }

    u32 pio::read32(u16) {
        return 0xffffffff;
    }

    void pio::write8(u16, u8) {}

    void pio::write16(u16, u16) {}

    void pio::write32(u16, u32) {}

    // ---- Panic reporting -------------------------------------------------

    const char* panic_arch_name() {
        return "ppc32";
    }

    u64 panic_address_space_root() {
        // Software-managed TLB: there is no root-table register to report.
        return 0;
    }

    namespace {
        /// One panic line.  The sink treats every call as a complete line
        /// (the dbg log sink appends the newline), so text is assembled here
        /// instead of being emitted character by character.
        class line {
            public:
            void add(const char* text) {
                while (*text != '\0') {
                    add_char(*text++);
                }
            }

            void add_hex(u32 value, u32 digits = 8) {
                for (u32 index = 0; index < digits; ++index) {
                    const u32 shift  = (digits - 1 - index) * 4;
                    const u32 nibble = (value >> shift) & 0xfu;

                    add_char(static_cast<char>(nibble < 10 ? '0' + nibble
                                                           : 'a' + nibble - 10));
                }
            }

            void emit(dbg::sink_fn sink, void* context) const {
                if (_length != 0)
                    sink(context, _text, _length);
            }

            private:
            void add_char(char value) {
                if (_length + 1 < sizeof _text)
                    _text[_length++] = value;
            }

            char _text[192]{};
            u32  _length = 0;
        };
    } // namespace

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        if (sink == nullptr)
            return;

        const auto* value = static_cast<const exception_frame*>(frame);
        if (value != nullptr) {
            line registers;

            registers.add("ppc: exception=");
            registers.add_hex(value->exception, 2);
            registers.add(" r1=");
            registers.add_hex(value->interrupted_stack);
            registers.add(" r3=");
            registers.add_hex(value->gpr3);
            registers.emit(sink, context);
        }

        // The frame's srr0/srr1 hold the image from the interrupt class's own
        // pair (SRR, CSRR or MCSRR); fall back to the raw SRR pair when there
        // is no frame.
        line registers;

        registers.add("ppc: srr0=");
        registers.add_hex(value != nullptr ? value->srr0 : ppc::read_spr<26>());
        registers.add(" srr1=");
        registers.add_hex(value != nullptr ? value->srr1 : ppc::read_spr<27>());
        registers.add(" dear=");
        registers.add_hex(ppc::read_spr<61>());
        registers.add(" esr=");
        registers.add_hex(ppc::read_spr<62>());
        registers.emit(sink, context);
    }
} // namespace astia::arch

namespace astia::arch::ppc {
    void install_boot_random_seed(const u8* bytes, usz length) {
        if (bytes == nullptr || length == 0)
            return;

        constexpr usz bytes_per_word = sizeof(u64);

        // Every stored word is reported as a whole strong word later, so a
        // seed that does not even fill one would be credited with entropy
        // that zero padding does not add.
        if (length < bytes_per_word)
            return;

        astia::arch::interrupt_spinlock_guard guard(boot_seed_lock);

        wipe_seed(0);

        boot_seed_count = 0;

        // A trailing partial word is kept too: it is zero-padded, not
        // dropped.
        for (usz offset = 0; offset < length && boot_seed_count < boot_seed_words;) {
            const usz available = length - offset;
            const usz take      = available < bytes_per_word ? available : bytes_per_word;

            u64 word = 0;

            for (usz byte = 0; byte < take; ++byte) {
                word |= static_cast<u64>(bytes[offset + byte]) << (8 * byte);
            }

            boot_seed[boot_seed_count++] = word;
            offset += take;
        }
    }
} // namespace astia::arch::ppc
