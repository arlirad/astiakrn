#pragma once

#include <astia/arch/signal_context.h>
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

    /// Return-side register image of a ring-3 caller on AArch64.  The generic
    /// code only selects a return path or adopts a signal context; the entry
    /// owns the byte layout.
    class syscall_return {
        public:
        static constexpr usz bytes = 22 * sizeof(u64);

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u64>(mode);
        }

        return_mode mode() const noexcept {
            return static_cast<return_mode>(raw_.mode);
        }

        u64 stack_pointer() const noexcept {
            return raw_.sp;
        }

        void set_resume_point(u64 elr, u64 sp, u64 spsr) noexcept {
            raw_.elr  = elr;
            raw_.sp   = sp;
            raw_.spsr = spsr;
        }

        void enter_signal(u64 handler, u64 stack, u64 signo, u64 info, u64 context,
                          u64 restorer) noexcept {
            raw_.mode = static_cast<u64>(return_mode::signal);
            raw_.x[0] = signo;
            raw_.x[1] = info;
            raw_.x[2] = context;
            raw_.x[3] = 0;
            raw_.x[4] = 0;
            raw_.x[5] = 0;
            raw_.elr  = handler;
            raw_.sp   = stack;
            raw_.spsr = 0; // EL0t, interrupts open for the handler.

            for (u64& value : raw_.callee) {
                value = 0;
            }

            raw_.x29 = 0;
            // The handler returns with `ret`, which branches through LR: the
            // restorer trampoline must be there, not the usual stack slot.
            raw_.x30 = restorer;
        }

        i64 restore_signal(const void* storage) noexcept {
            if (storage == nullptr)
                return -1;

            raw_      = *static_cast<const layout*>(storage);
            raw_.mode = static_cast<u64>(return_mode::sigreturn);

            // Reinstall the FPSIMD file the handler was allowed to clobber.
            // Only reached for a context validate_signal_context accepted.
            astia_aarch64_restore_signal_fp(storage);

            return static_cast<i64>(raw_.x[0]);
        }

        private:
        struct layout {
            u64 mode;
            u64 x[6];       ///< x0..x5 (return value / syscall arguments).
            u64 elr;        ///< ELR_EL1.
            u64 spsr;       ///< SPSR_EL1.
            u64 sp;         ///< SP_EL0.
            u64 callee[10]; ///< x19..x28.
            u64 x29;
            u64 x30;
        };

        static_assert(sizeof(layout) == bytes);

        layout raw_{};

        friend user_context caller_image(const syscall_return& image, u64, u64, u64, u64,
                                         u64, u64, u64);
        friend void capture_signal_context(void* storage, const syscall_return& image,
                                           i64 result, u32 blocked, bool alt_stack);
        friend void syscall_entry_capture(syscall_return& image, const u64* args, u64 elr,
                                          u64 spsr, u64 sp, const u64* callee, u64 fp,
                                          u64 lr);
        friend void syscall_entry_return(syscall_return& image, u64* args, u64& elr,
                                         u64& spsr, u64& sp, u64* callee, u64& fp,
                                         u64& lr, i64 result);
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
