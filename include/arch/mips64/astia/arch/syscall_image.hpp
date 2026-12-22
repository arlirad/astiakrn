#pragma once

#include <astia/arch/mips/cp0.hpp>
#include <astia/arch/signal_context.h>
#include <astia/common.hpp>

#include <concepts>

// n64 return image for a ring-3 caller.
//
// MIPS syscall convention: number in v0, arguments a0-a3 plus a4/a5 ($8/$9),
// result in v0.  The image also carries the registers an ERET needs (epc,
// status, sp), the callee-saved set, HI/LO and CP0 UserLocal (the TLS thread
// pointer on MIPS64r2).
namespace astia::arch {
    class user_context;

    /// Selects what the exit path does with the return image.
    enum class return_mode : u64 {
        ordinary  = 0,
        signal    = 1,
        sigreturn = 2,
    };

    class syscall_return {
        public:
        static constexpr usz bytes = 26 * sizeof(u64);

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u64>(mode);
        }

        return_mode mode() const noexcept {
            return static_cast<return_mode>(raw_.mode);
        }

        u64 stack_pointer() const noexcept {
            return raw_.sp;
        }

        /// Update the TLS thread pointer the return path will install in
        /// CP0 UserLocal.  execve uses it: it resumes the saved trap frame
        /// without a context switch, so the live register alone is not
        /// enough - the frame the entry erets through must carry it too.
        void set_userlocal(u64 value) noexcept {
            raw_.userlocal = value;
        }

        void set_resume_point(u64 epc, u64 sp, u64 status) noexcept {
            raw_.epc    = epc;
            raw_.sp     = sp;
            raw_.status = status;
        }

        /// Build the image that enters a user signal handler.  Status keeps
        /// EXL set (see mips::cp0::status_user_entry) so ERET performs the
        /// switch into user mode.
        void enter_signal(u64 handler, u64 stack, u64 signo, u64 info, u64 context,
                          u64 restorer) noexcept {
            raw_.mode   = static_cast<u64>(return_mode::signal);
            raw_.a0     = signo;
            raw_.a1     = info;
            raw_.a2     = context;
            raw_.a3     = 0;
            raw_.arg4   = 0;
            raw_.arg5   = 0;
            raw_.epc    = handler;
            raw_.sp     = stack;
            raw_.status = mips::cp0::status_user_entry;

            for (u64& value : raw_.callee) {
                value = 0;
            }

            // MIPS PIC code anchors its GOT on t9 = the entry address; the
            // handler prologue reads it before any code of its own runs.
            raw_.t9 = handler;
            raw_.fp = 0;
            raw_.ra = restorer;
        }

        i64 restore_signal(const void* storage) noexcept {
            if (storage == nullptr)
                return -1;

            raw_      = *static_cast<const layout*>(storage);
            raw_.mode = static_cast<u64>(return_mode::sigreturn);

            // The CP1 tail lives past the syscall image: restore it from the
            // full context, not from raw_.
            astia_mips64_restore_signal_fp(storage);

            return static_cast<i64>(raw_.v0);
        }

        private:
        struct layout {
            u64 mode;
            u64 v0, v1;
            u64 a0, a1, a2, a3;
            u64 arg4, arg5;
            u64 epc;
            u64 status;
            u64 sp;
            u64 callee[8]; ///< s0-s7.
            u64 fp;
            u64 ra;
            u64 hi;
            u64 lo;
            u64 userlocal; ///< CP0 UserLocal (TLS thread pointer).
            u64 t9;        ///< PIC call anchor; the signal handler entry seeds it.
        };

        static_assert(sizeof(layout) == bytes);

        layout raw_{};

        friend user_context caller_image(const syscall_return& image, u64, u64, u64, u64,
                                         u64, u64, u64);
        friend void capture_signal_context(void* storage, const syscall_return& image,
                                           i64 result, u32 blocked, bool alt_stack);
        friend void syscall_entry_capture(syscall_return& image, const u64* args, u64 epc,
                                          u64 status, u64 sp, const u64* callee, u64 fp,
                                          u64 lr, u64 t9, u64 userlocal);
        friend void syscall_entry_return(syscall_return& image, u64* args, u64& epc,
                                         u64& status, u64& sp, u64* callee, u64& fp,
                                         u64& lr, u64& t9, u64& userlocal, i64 result);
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
