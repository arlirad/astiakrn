#pragma once

#include <astia/arch/signal_context.h>
#include <astia/common.hpp>

#include <concepts>

// SPARC V8 syscall return image.
//
// The syscall trap enters through the common trap entry, so the image the
// generic exit path manipulates is a register snapshot rather than a hardware
// structure: %o0-%o5 carry the arguments and the return value, %pc/%npc/%psr
// are the resume point, %o6 the user stack, and the %l/%i windows hold the
// callee-saved set a resumed thread must see unchanged.  The thread pointer is
// kept with the image because SPARC stores it in %g7, a global register that
// does not survive a context switch on its own.
//
// SPARC V8 is ILP32, but the image uses 64-bit slots: generic code treats it
// as opaque words and the extra width keeps the layout free of unaligned
// 64-bit ABI concerns.
namespace astia::arch {
    class user_context;
    struct context;

    /// Selects what the exit path does with the return image.
    enum class return_mode : u64 {
        ordinary  = 0,
        signal    = 1,
        sigreturn = 2,
    };

    /// Return-side register image of a ring-3 caller on SPARC.
    class syscall_return {
        public:
        static constexpr usz bytes = 29 * sizeof(u64);

        /// Bit 32 of `mode` marks an image whose resume point was moved by the
        /// dispatcher (execve's set_resume_point): the PC is no longer the
        /// address of the TA that was interrupted.
        static constexpr u64 resume_moved = u64{1} << 32;

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u64>(mode);
        }

        return_mode mode() const noexcept {
            return static_cast<return_mode>(raw_.mode & 0xffffffffu);
        }

        u64 stack_pointer() const noexcept {
            return raw_.sp;
        }

        /// Whether the dispatcher moved the resume point (execve).
        bool resume_point_moved() const noexcept {
            return (raw_.mode & resume_moved) != 0;
        }

        void set_resume_point(u64 pc, u64 sp, u64 psr) noexcept {
            raw_.pc = pc;
            // A trap resumes at the saved nPC; the ordinary path has no
            // branch delay slot, so the next instruction follows PC.
            raw_.npc = pc + 4;
            raw_.sp  = sp;
            // The return path always executes RETT from supervisor mode:
            // keep S=1, force PS=0 (return to user) and ET=0 (RETT
            // re-enables traps), and leave PIL 0 / EF clear (the kernel owns
            // both on a user return).  `psr` supplies only user-visible flag
            // bits; CWP is the live trap window's.
            raw_.psr = (psr & ~(0x20u | 0x40u | 0xf00u | 0x1000u)) | 0x80u;
            raw_.mode |= resume_moved;
        }

        void enter_signal(u64 handler, u64 stack, u64 signo, u64 info, u64 context,
                          u64 restorer) noexcept {
            raw_.mode = static_cast<u64>(return_mode::signal);
            raw_.o[0] = signo;
            raw_.o[1] = info;
            raw_.o[2] = context;
            raw_.o[3] = 0;
            raw_.o[4] = 0;
            raw_.o[5] = 0;
            raw_.pc   = handler;
            raw_.npc  = handler + 4;
            raw_.sp   = stack;
            // Pre-RETT PSR: supervisor now, PS=0 (return to user), ET=0
            // (RETT re-enables traps), PIL 0 so the handler runs with
            // interrupts open, EF clear (no FPU context switching yet).
            // CWP stays the trap window's.
            raw_.psr = (raw_.psr & ~(0x20u | 0x40u | 0xf00u | 0x1000u)) | 0x80u;

            // The handler returns through %i7 | %o7 and `ret` adds 8, so the
            // restorer function is entered at its first instruction.
            raw_.o7 = restorer - 8;
        }

        i64 restore_signal(const void* storage) noexcept {
            if (storage == nullptr)
                return -1;

            raw_ = *static_cast<const layout*>(storage);

            // The FP file lives in the versioned extension past the layout;
            // restore it from the full context, not from raw_.
            astia_sparc_restore_signal_fp(storage);

            // A syscall-delivered context keeps the interrupted TA address in
            // the high half of `mode` (%y rides in the unused thread-pointer
            // slot).  If the handler left the TA address in place, resume
            // after the syscall instead of executing it again with %g1 still
            // holding the sigreturn number.
            const u64 interrupted = raw_.mode >> 32;

            if (interrupted != 0 && raw_.pc == interrupted) {
                raw_.pc  = raw_.npc;
                raw_.npc = raw_.npc + 4;
            }

            raw_.mode = static_cast<u64>(return_mode::sigreturn);

            return static_cast<i64>(raw_.o[0]);
        }

        private:
        struct layout {
            u64 mode;
            u64 o[6]; ///< %o0..%o5 (return value / syscall arguments).
            u64 pc;   ///< Resume %pc.
            u64 npc;  ///< Resume %npc.
            u64 psr;  ///< Pre-RETT %psr (supervisor, PS=0, ET=0).
            u64 sp;   ///< Resume %o6 (user stack pointer).
            u64 o7;   ///< Resume %o7 (handler return address while a signal runs).
            u64 l[8]; ///< %l0..%l7.
            u64 i[8]; ///< %i0..%i7 (%i6 frame pointer, %i7 return address).
            u64 tp;   ///< Thread pointer (%g7).
        };

        static_assert(sizeof(layout) == bytes);

        layout raw_{};

        friend user_context caller_image(const syscall_return& image, u64, u64, u64, u64,
                                         u64, u64, u64);
        friend void capture_signal_context(void* storage, const syscall_return& image,
                                           i64 result, u32 blocked, bool alt_stack);
        friend void syscall_entry_capture(syscall_return& image, const u64* args, u64 pc,
                                          u64 npc, u64 psr, u64 sp, const u64* callee,
                                          u64 fp, u64 lr, u64 o7, u64 y);
        friend void syscall_entry_return(syscall_return& image, u64* args, u64& pc,
                                         u64& npc, u64& psr, u64& sp, u64* callee,
                                         u64& fp, u64& lr, u64& o7, u64& y, i64 result);
        friend void context_activate_fs_base(const context* value, syscall_return& image);
    };

    static_assert(sizeof(syscall_return) == syscall_return::bytes);

    template <typename Image>
    concept syscall_return_image = requires(Image image) {
        { image.set_mode(return_mode::ordinary) };
        { image.mode() } -> std::same_as<return_mode>;
        { image.stack_pointer() } -> std::convertible_to<u64>;
        { image.set_resume_point(u64{}, u64{}, u64{}) };
        { image.enter_signal(u64{}, u64{}, u64{}, u64{}, u64{}, u64{}) };
        { image.restore_signal(static_cast<const void*>(nullptr)) } -> std::same_as<i64>;
    };

    static_assert(syscall_return_image<syscall_return>);
} // namespace astia::arch
