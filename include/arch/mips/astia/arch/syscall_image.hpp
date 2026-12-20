#pragma once

#include <astia/common.hpp>

#include <concepts>

namespace astia::arch {
    class user_context;

    /// Selects what the exit path does with the return image.
    enum class return_mode : u64 {
        ordinary  = 0,
        signal    = 1,
        sigreturn = 2,
    };

    /// Return-side register image of an O32 ring-3 caller.  Generic code only
    /// selects a return path or adopts a signal context; the entry owns the
    /// byte layout.
    ///
    /// O32 conventions: the syscall number is in v0, arguments in a0-a3 (with
    /// a4/a5 on the stack), and the result in v0 (v1 is the error indicator).
    class syscall_return {
        public:
        static constexpr usz bytes = 36 * sizeof(u64);

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u64>(mode);
        }

        return_mode mode() const noexcept {
            return static_cast<return_mode>(raw_.mode);
        }

        u64 stack_pointer() const noexcept {
            return raw_.sp;
        }

        void set_resume_point(u64 epc, u64 sp, u64 status) noexcept {
            raw_.epc = epc;
            raw_.sp  = sp;
            // MIPS keeps the trap's privilege level and interrupt mask.
            // The saved status already names user mode, has EXL set (so the
            // return sequence can reload Status without switching mode
            // early) and carries the enabled IM lines; `status` is a
            // PSTATE-style flag word that is zero on this port.  Replacing
            // Status with it would return to the new image in kernel mode
            // with interrupts off.
            raw_.status |= status;
        }

        void enter_signal(u64 handler, u64 stack, u64 signo, u64 info, u64 context,
                          u64 restorer) noexcept {
            raw_.mode = static_cast<u64>(return_mode::signal);
            raw_.a0   = signo;
            raw_.a1   = info;
            raw_.a2   = context;
            raw_.a3   = 0;
            raw_.arg4 = 0;
            raw_.arg5 = 0;
            raw_.epc  = handler;
            raw_.sp   = stack;
            // Return to user mode: keep the saved KSU and interrupt mask and
            // open interrupts.  EXL must stay set in the frame: the return
            // sequence reloads it with mtc0 and then keeps reading the kernel
            // stack, so clearing it here would switch to user mode before
            // eret and fault on the next kernel instruction.
            raw_.status |= 0x3u;

            for (u64& value : raw_.callee) {
                value = 0;
            }

            raw_.fp = 0;
            // The handler returns through $ra to the restorer trampoline.
            raw_.ra = restorer;
        }

        i64 restore_signal(const void* storage) noexcept {
            if (storage == nullptr)
                return -1;

            raw_      = *static_cast<const layout*>(storage);
            raw_.mode = static_cast<u64>(return_mode::sigreturn);

            return static_cast<i64>(raw_.v0);
        }

        private:
        struct layout {
            u64 mode;
            u64 v0;
            u64 v1;
            u64 a0;
            u64 a1;
            u64 a2;
            u64 a3;
            u64 arg4; ///< O32 stack argument slot 0.
            u64 arg5; ///< O32 stack argument slot 1.
            u64 epc;
            u64 status;
            u64 sp;
            u64 callee[8]; ///< s0-s7.
            u64 fp;
            u64 ra;
            u64 gp;
            u64 hi;
            u64 lo;
            /// Caller-saved set the O32 ABI lets a C handler clobber.  They
            /// are appended after the original fields so every pre-existing
            /// offset (signal context, fork bootstrap) stays put.
            u64 at;
            u64 t0;
            u64 t1;
            u64 t2;
            u64 t3;
            u64 t4;
            u64 t5;
            u64 t6;
            u64 t7;
            u64 t8;
            u64 t9;
        };

        static_assert(sizeof(layout) == bytes);

        layout raw_{};

        friend user_context caller_image(const syscall_return& image, u64, u64, u64, u64,
                                         u64, u64, u64);
        friend void capture_signal_context(void* storage, const syscall_return& image,
                                           i64 result, u32 blocked, bool alt_stack);
        friend void syscall_entry_capture(syscall_return& image, const u64* args, u64 epc,
                                          u64 status, u64 sp, const u64* callee, u64 fp,
                                          u64 ra, u64 gp, u64 at, const u64* temporaries,
                                          u64 hi, u64 lo);
        friend void syscall_entry_return(syscall_return& image, u64* args, u64& epc,
                                         u64& status, u64& sp, u64* callee, u64& fp,
                                         u64& ra, u64& gp, u64& at, u64* temporaries,
                                         u64& hi, u64& lo, i64 result);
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
