#include <astia/arch/syscall_image.hpp>
#include <astia/common.hpp>

#include "syscall_entry.hpp"

// ARMv7 syscall return image.  The SVC vector stub saved r0-r12, the banked
// lr, pc and cpsr on the supervisor stack; these helpers pack that frame into
// the arch-owned image and apply the image back to the frame.  The frozen
// userspace ABI carries the call number in r7, the arguments in r0-r5 and the
// result in r0.
namespace astia::arch {
    namespace {
        // The process layer's C door and IRQ-exit handoff: weak, because the
        // bring-up image links this arch library without the generic sys graph.
        extern "C" i64 astia_syscall_dispatch(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3,
                                              u64 a4, u64 a5, syscall_return* image)
            __attribute__((weak));
        extern "C" void astia_reschedule_if_needed() __attribute__((weak));

        // USR and SYS share the banked r13/r14, so switching to SYS from the
        // SVC handler reads or writes the interrupted user stack and link
        // register without touching the supervisor stack.  IRQs stay masked
        // across the switch: SYS shares the SVC CPSR.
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
    } // namespace

    void syscall_entry_capture(syscall_return& image, const u64* args, u64 pc, u64 cpsr,
                               u64 sp, const u32* callee, u32 fp, u32 lr) {
        auto& out = image.raw_;

        out.mode = static_cast<u32>(return_mode::ordinary);

        for (u32 index = 0; index < 7; ++index) {
            out.r[index] = static_cast<u32>(args[index]);
        }

        out.pc   = static_cast<u32>(pc);
        out.cpsr = static_cast<u32>(cpsr);
        out.sp   = static_cast<u32>(sp);

        for (u32 index = 0; index < 7; ++index) {
            out.callee[index] = callee[index];
        }

        out.fp = fp;
        out.lr = lr;
    }

    void syscall_entry_return(syscall_return& image, u64* args, u64& pc, u64& cpsr,
                              u64& sp, u32* callee, u32& fp, u32& lr, i64 result) {
        const return_mode mode = image.mode();

        if (mode == return_mode::ordinary) {
            // The image normally mirrors the saved frame, but execve rewrites
            // its resume point; apply it instead of assuming the syscall
            // returns to the instruction after the SVC.
            args[0] = static_cast<u32>(result);

            for (u32 index = 1; index < 7; ++index) {
                args[index] = image.raw_.r[index];
            }
        }
        else {
            // signal and sigreturn both replace the interrupted image: the
            // entry resumes at the handler (or the saved frame) with the
            // caller-saved arguments from the image.  A signal handler starts
            // with r0 = signo; sigreturn restores the interrupted return
            // value.
            for (u32 index = 1; index < 7; ++index) {
                args[index] = image.raw_.r[index];
            }

            args[0] =
                mode == return_mode::signal ? image.raw_.r[0] : static_cast<u32>(result);
        }

        // r4-r10 are the callee-saved half of the image and overlap the
        // argument registers r4-r6; both copies agree for an ordinary return.
        for (u32 index = 0; index < 7; ++index) {
            callee[index] = image.raw_.callee[index];
        }

        pc   = image.raw_.pc;
        cpsr = image.raw_.cpsr;
        sp   = image.raw_.sp;
        fp   = image.raw_.fp;
        lr   = image.raw_.lr;
    }
} // namespace astia::arch

namespace astia::arch::armv7 {
    bool handle_user_svc(exception_frame& frame) {
        if (astia_syscall_dispatch == nullptr)
            return false;

        u64 args[7] = {frame.r[0], frame.r[1], frame.r[2], frame.r[3],
                       frame.r[4], frame.r[5], frame.r[6]};

        u32 callee[7] = {frame.r[4], frame.r[5], frame.r[6], frame.r[7],
                         frame.r[8], frame.r[9], frame.r[10]};

        u32 fp = frame.r[11];

        // The interrupted user r13/r14 are banked; pull them into the image
        // through SYS so fork and signal delivery resume the caller exactly.
        u64 sp = read_user_stack();
        u32 lr = read_user_link();

        u64 pc   = frame.pc;
        u64 cpsr = frame.cpsr;

        syscall_return image{};

        syscall_entry_capture(image, args, pc, cpsr, sp, callee, fp, lr);

        const i64 result = astia_syscall_dispatch(frame.r[7], args[0], args[1], args[2],
                                                  args[3], args[4], args[5], &image);

        // A blocking syscall may have asked for a reschedule while it ran.
        // Switch only at this boundary, never inside interrupt dispatch.
        if (astia_reschedule_if_needed != nullptr)
            astia_reschedule_if_needed();

        syscall_entry_return(image, args, pc, cpsr, sp, callee, fp, lr, result);

        for (u32 index = 0; index < 7; ++index) {
            frame.r[index] = static_cast<u32>(args[index]);
        }

        // r4-r10 are callee-saved and overlap the argument registers r4-r6;
        // both copies agree for an ordinary return.
        for (u32 index = 0; index < 7; ++index) {
            frame.r[4 + index] = callee[index];
        }

        frame.r[11] = fp;
        frame.pc    = static_cast<u32>(pc);
        frame.cpsr  = static_cast<u32>(cpsr);

        write_user_state(static_cast<u32>(sp), lr);

        return true;
    }
} // namespace astia::arch::armv7
