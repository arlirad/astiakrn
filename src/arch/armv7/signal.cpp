#include <astia/arch/exception_frame.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>
#include <astia/common.hpp>
#include <astia/signal.hpp>

#include "context.hpp"
#include "fault_dispatch.hpp"
#include "signal_context.hpp"

namespace astia::arch {
    // The restorer reads the context from the slot the delivery reserved;
    // tie the C constant to the reserve so they cannot drift apart.
    static_assert(ASTIA_SIGNAL_CONTEXT_STACK_OFFSET == signal_frame_reserve,
                  "the restorer context slot must follow the frame reserve");

    namespace {
        user_fault_handler        user_fault_hook        = nullptr;
        user_fault_signal_handler user_fault_signal_hook = nullptr;

        /// The USR stack and link registers are banked.  SYS is their
        /// privileged alias, so switching there from SVC reads or writes the
        /// user values without touching the supervisor stack.
        [[nodiscard]] u32 read_user_stack() {
            u32 value = 0;

            // Force a scratch register: letting the compiler pick an
            // operand register can hand us sp or lr, which the SYS-mode
            // switch itself uses.
            register u32 scratch asm("r0") = 0;

            __asm__ volatile("cps #0x1f\n\tmov r0, sp\n\tcps #0x13"
                             : "=r"(scratch)
                             :
                             : "memory");

            value = scratch;

            return value;
        }

        [[nodiscard]] u32 read_user_link() {
            u32 value = 0;

            register u32 scratch asm("r1") = 0;

            __asm__ volatile("cps #0x1f\n\tmov r1, lr\n\tcps #0x13"
                             : "=r"(scratch)
                             :
                             : "memory");

            value = scratch;

            return value;
        }

        void write_user_state(u32 stack, u32 link) {
            register u32 stack_reg asm("r0") = stack;
            register u32 link_reg asm("r1")  = link;

            __asm__ volatile("cps #0x1f\n\tmov sp, r0\n\tmov lr, r1\n\tcps #0x13"
                             :
                             : "r"(stack_reg), "r"(link_reg)
                             : "memory");
        }

        [[nodiscard]] bool from_user(u32 cpsr) {
            return armv7::user_mode_cpsr(cpsr);
        }
    } // namespace

    static_assert(sizeof(astia_armv7_signal_context_t) <= max_signal_context_bytes);
    static_assert(sizeof(astia_armv7_syscall_image_t) == syscall_return::bytes);

    // The fault dispatchers hand the stub's exception frame to the generic
    // signal boundary through interrupt_frame, so both images must stay
    // interchangeable register for register.
    static_assert(sizeof(interrupt_frame) == armv7::exception_frame_size);
    static_assert(__builtin_offsetof(interrupt_frame, pc) ==
                  armv7::exception_frame_pc_offset);
    static_assert(__builtin_offsetof(interrupt_frame, cpsr) ==
                  armv7::exception_frame_cpsr_offset);

    // The sigreturn side of the context ABI: adopt the saved integer image
    // and reinstall the VFP/NEON file the handler received.  Whatever the
    // handler wrote into the context in user memory is honoured - the same
    // trust the GPR image gets after validate_signal_context accepted it.
    i64 syscall_return::restore_signal(const void* storage) noexcept {
        if (storage == nullptr)
            return -1;

        const auto& saved = *static_cast<const astia_armv7_signal_context_t*>(storage);

        raw_      = layout{};
        raw_.mode = static_cast<u32>(return_mode::sigreturn);

        for (u32 index = 0; index < 7; ++index) {
            raw_.r[index]      = saved.image.r[index];
            raw_.callee[index] = saved.image.callee[index];
        }

        raw_.pc   = saved.image.pc;
        raw_.cpsr = saved.image.cpsr;
        raw_.sp   = saved.image.sp;
        raw_.fp   = saved.image.fp;
        raw_.lr   = saved.image.lr;

        armv7::armv7_vfp_restore(&saved.vfp);

        return static_cast<i64>(raw_.r[0]);
    }

    usz signal_context_bytes() {
        return sizeof(astia_armv7_signal_context_t);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<astia_armv7_signal_context_t*>(storage);

        out            = astia_armv7_signal_context_t{};
        out.image.mode = 0; // ordinary

        for (u32 index = 0; index < 7; ++index) {
            out.image.r[index] = image.raw_.r[index];
        }

        out.image.r[0] = static_cast<u32>(result);
        out.image.pc   = image.raw_.pc;
        out.image.cpsr = image.raw_.cpsr;
        out.image.sp   = image.raw_.sp;

        for (u32 index = 0; index < 7; ++index) {
            out.image.callee[index] = image.raw_.callee[index];
        }

        out.image.fp = image.raw_.fp;
        out.image.lr = image.raw_.lr;
        out.blocked  = blocked;
        out.flags    = alt_stack ? armv7::signal_context_alt_stack : 0;
        out.fault_pc = 0;

        // The interrupted thread's hardware floating-point file.  The kernel
        // is soft-float, so the live registers are still the caller's.
        armv7::armv7_vfp_save(&out.vfp);
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<astia_armv7_signal_context_t*>(storage);

        out            = astia_armv7_signal_context_t{};
        out.image.mode = 0; // ordinary

        for (u32 index = 0; index < 7; ++index) {
            out.image.r[index] = frame.r[index];
        }

        out.image.pc   = frame.pc;
        out.image.cpsr = frame.cpsr;
        out.image.sp   = from_user(frame.cpsr) ? read_user_stack() : 0;

        for (u32 index = 0; index < 7; ++index) {
            out.image.callee[index] = frame.r[4 + index];
        }

        out.image.fp = frame.r[11];
        out.image.lr = from_user(frame.cpsr) ? read_user_link() : frame.lr;

        out.blocked = blocked;
        out.flags   = (alt_stack ? armv7::signal_context_alt_stack : 0) |
                    armv7::signal_context_fault;
        out.fault_pc = frame.pc;

        // The faulting thread's VFP/NEON file, saved before the handler can
        // clobber it.
        armv7::armv7_vfp_save(&out.vfp);
    }

    signal_restore_state validate_signal_context(const void* storage) {
        if (storage == nullptr)
            return {};

        return armv7::validate_signal_context_image(
            *static_cast<const astia_armv7_signal_context_t*>(storage));
    }

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        if (frame == nullptr || !from_user(frame->cpsr))
            return 0;

        return read_user_stack();
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        frame->r[0] = static_cast<u32>(signo);
        frame->r[1] = static_cast<u32>(info);
        frame->r[2] = static_cast<u32>(context);

        for (u32 index = 3; index < 7; ++index) {
            frame->r[index] = 0;
        }

        frame->pc = static_cast<u32>(handler);

        if (from_user(frame->cpsr)) {
            // The handler runs on the signal stack and returns through LR.
            write_user_state(static_cast<u32>(stack), static_cast<u32>(restorer));
        }
    }

    bool register_user_fault_handler(user_fault_handler handler) {
        if (user_fault_hook != nullptr && user_fault_hook != handler)
            return false;

        user_fault_hook = handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        if (user_fault_signal_hook != nullptr && user_fault_signal_hook != handler)
            return false;

        user_fault_signal_hook = handler;

        return true;
    }

    bool repair_user_fault(u32 far, bool write) {
        return user_fault_hook != nullptr && user_fault_hook(far, write);
    }

    namespace {
        /// Bridge the arch exception frame into the generic interrupt image,
        /// hand it to the process layer's signal hook with `error`, then
        /// publish any rewrite (handler entry) back into the frame the stub
        /// restores.
        [[nodiscard]] bool deliver_user_exception(armv7::exception_frame& frame,
                                                  u32 address, u32 error) {
            if (user_fault_signal_hook == nullptr)
                return false;

            constexpr u32 gpr_count = armv7::exception_frame_gpr_count;

            interrupt_frame image{};

            for (u32 index = 0; index < gpr_count; ++index) {
                image.r[index] = frame.r[index];
            }

            image.lr   = frame.lr;
            image.pc   = frame.pc;
            image.cpsr = frame.cpsr;

            if (!user_fault_signal_hook(&image, address, error))
                return false;

            for (u32 index = 0; index < gpr_count; ++index) {
                frame.r[index] = image.r[index];
            }

            frame.lr   = image.lr;
            frame.pc   = image.pc;
            frame.cpsr = image.cpsr;

            return true;
        }
    } // namespace

    /// Classify the non-memory exceptions the fault paths hand over.  The
    /// undefined dispatcher passes fault_error_ill for a plain undefined
    /// instruction and fault_error_fpe when FPEXC.EX marked a trapped VFP
    /// exception; everything else keeps the generic SIGSEGV/SIGBUS mapping.
    signal_number user_exception_signal(u64 error) {
        return armv7::exception_signal(static_cast<u32>(error));
    }

    bool deliver_user_fault(armv7::exception_frame& frame, u32 address, u32 status) {
        // The generic hook decodes an x86-style error word; hand it the ARM
        // fault class in that shape instead of the raw DFSR/IFSR.
        return deliver_user_exception(frame, address, armv7::generic_fault_error(status));
    }

    bool deliver_user_undefined(armv7::exception_frame& frame, u32 address,
                                bool fp_exception) {
        return deliver_user_exception(frame, address,
                                      fp_exception ? armv7::fault_error_fpe
                                                   : armv7::fault_error_ill);
    }
} // namespace astia::arch
