#include <astia/arch/syscall_image.hpp>
#include <astia/common.hpp>

// ARMv7 syscall return image.  The SVC vector stub saved r0-r12, the banked
// lr, pc and cpsr on the supervisor stack; these helpers pack that frame into
// the arch-owned image and apply the image back to the frame.  The frozen
// userspace ABI carries the call number in r7, the arguments in r0-r5 and the
// result in r0.
namespace astia::arch {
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
