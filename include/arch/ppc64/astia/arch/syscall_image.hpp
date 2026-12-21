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

    /// Return-side register image of a ring-3 caller on ppc64.
    class syscall_return {
        public:
        static constexpr usz bytes = 39 * sizeof(u64);

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u64>(mode);
        }

        return_mode mode() const noexcept {
            return static_cast<return_mode>(raw_.mode);
        }

        u64 stack_pointer() const noexcept {
            return raw_.sp;
        }

        void set_resume_point(u64 pc, u64 sp, u64 flags) noexcept {
            raw_.srr0 = pc;
            raw_.sp   = sp;
            raw_.srr1 = flags;
        }

        void enter_signal(u64 handler, u64 stack, u64 signo, u64 info, u64 context,
                          u64 restorer) noexcept {
            raw_.mode = static_cast<u64>(return_mode::signal);
            raw_.r3   = signo;
            raw_.r4   = info;
            raw_.r5   = context;
            raw_.r6   = 0;
            raw_.r7   = 0;
            raw_.r8   = 0;
            raw_.srr0 = handler;
            raw_.sp   = stack;
            raw_.srr1 = 0;

            for (u64& value : raw_.callee) {
                value = 0;
            }

            raw_.lr = restorer;
        }

        i64 restore_signal(const void* storage) noexcept {
            if (storage == nullptr)
                return -1;

            raw_      = *static_cast<const layout*>(storage);
            raw_.mode = static_cast<u64>(return_mode::sigreturn);

            return static_cast<i64>(raw_.r3);
        }

        private:
        struct layout {
            u64 mode;
            u64 r3, r4, r5, r6, r7, r8;
            u64 srr0;
            u64 srr1;
            u64 sp;
            u64 callee[18]; // r14..r31
            u64 lr;
            u64 r2;
            /// The rest of the caller's integer state that fork must hand
            /// the child: CR, the volatile GPRs the argument window does not
            /// cover, XER/CTR and the ELFv2 thread pointer.  The byte order
            /// is pinned against the stores in exception.S.
            u64 cr;
            u64 r0;
            u64 r9, r10, r11, r12;
            u64 xer;
            u64 ctr;
            u64 r13;
        };

        static_assert(sizeof(layout) == bytes);

        layout raw_{};

        friend user_context caller_image(const syscall_return& image, u64, u64, u64, u64,
                                         u64, u64, u64);
        friend void capture_signal_context(void* storage, const syscall_return& image,
                                           i64 result, u32 blocked, bool alt_stack);
        friend void syscall_entry_capture(syscall_return& image, const u64* args,
                                          u64 srr0, u64 srr1, u64 sp, const u64* callee,
                                          u64 lr, u64 r2);
        friend void syscall_entry_return(syscall_return& image, u64* args, u64& srr0,
                                         u64& srr1, u64& sp, u64* callee, u64& lr,
                                         u64& r2, i64 result);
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
