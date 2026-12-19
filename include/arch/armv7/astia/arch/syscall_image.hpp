#pragma once

#include <astia/common.hpp>

#include <concepts>

namespace astia::arch {
    class user_context;

    /// Selects what the exit path does with the return image.
    enum class return_mode : u32 {
        ordinary  = 0,
        signal    = 1,
        sigreturn = 2,
    };

    /// Return-side register image of a user caller on ARMv7.  The generic
    /// code only selects a return path or adopts a signal context; the entry
    /// owns the byte layout.
    class syscall_return {
        public:
        static constexpr usz bytes = 20 * sizeof(u32);

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u32>(mode);
        }

        return_mode mode() const noexcept {
            return static_cast<return_mode>(raw_.mode);
        }

        u32 stack_pointer() const noexcept {
            return raw_.sp;
        }

        void set_resume_point(u64 pc, u64 sp, u64 cpsr) noexcept {
            raw_.pc   = static_cast<u32>(pc);
            raw_.sp   = static_cast<u32>(sp);
            raw_.cpsr = static_cast<u32>(cpsr);
        }

        void enter_signal(u64 handler, u64 stack, u64 signo, u64 info, u64 context,
                          u64 restorer) noexcept {
            raw_.mode = static_cast<u32>(return_mode::signal);
            raw_.r[0] = static_cast<u32>(signo);
            raw_.r[1] = static_cast<u32>(info);
            raw_.r[2] = static_cast<u32>(context);
            raw_.r[3] = 0;
            raw_.r[4] = 0;
            raw_.r[5] = 0;
            raw_.r[6] = 0;
            raw_.pc   = static_cast<u32>(handler);
            raw_.sp   = static_cast<u32>(stack);
            raw_.cpsr = 0x10; // USR mode, interrupts open for the handler.

            for (u32& value : raw_.callee) {
                value = 0;
            }

            raw_.fp = 0;
            // The handler returns through LR: the restorer trampoline must be
            // there, not the usual stack slot.
            raw_.lr = static_cast<u32>(restorer);
        }

        i64 restore_signal(const void* storage) noexcept {
            if (storage == nullptr)
                return -1;

            raw_      = *static_cast<const layout*>(storage);
            raw_.mode = static_cast<u32>(return_mode::sigreturn);

            return static_cast<i64>(raw_.r[0]);
        }

        private:
        struct layout {
            u32 mode;
            u32 r[7];      ///< r0-r6 (return value / syscall arguments).
            u32 pc;        ///< Resume address.
            u32 cpsr;      ///< Resume status.
            u32 sp;        ///< User stack pointer.
            u32 callee[7]; ///< r4-r10.
            u32 fp;        ///< r11.
            u32 lr;        ///< r14.
        };

        static_assert(sizeof(layout) == bytes);
        static_assert(__builtin_offsetof(layout, mode) == 0);
        static_assert(__builtin_offsetof(layout, r) == 4);
        static_assert(__builtin_offsetof(layout, pc) == 32);
        static_assert(__builtin_offsetof(layout, cpsr) == 36);
        static_assert(__builtin_offsetof(layout, sp) == 40);
        static_assert(__builtin_offsetof(layout, callee) == 44);
        static_assert(__builtin_offsetof(layout, fp) == 72);
        static_assert(__builtin_offsetof(layout, lr) == 76);

        layout raw_{};

        friend user_context caller_image(const syscall_return& image, u64, u64, u64, u64,
                                         u64, u64, u64);
        friend void capture_signal_context(void* storage, const syscall_return& image,
                                           i64 result, u32 blocked, bool alt_stack);
        friend void syscall_entry_capture(syscall_return& image, const u64* args, u64 pc,
                                          u64 cpsr, u64 sp, const u32* callee, u32 fp,
                                          u32 lr);
        friend void syscall_entry_return(syscall_return& image, u64* args, u64& pc,
                                         u64& cpsr, u64& sp, u32* callee, u32& fp,
                                         u32& lr, i64 result);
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
