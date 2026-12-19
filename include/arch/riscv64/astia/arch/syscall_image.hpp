#pragma once

#include <astia/arch/signal_context.h>
#include <astia/common.hpp>

#include <concepts>
#include <cstddef>

namespace astia::arch {
    class user_context;
    inline constexpr u64 sstatus_fs_mask        = u64{3} << 13;
    inline constexpr u64 sstatus_fs_initial     = u64{1} << 13;
    inline constexpr u64 sstatus_fs_dirty       = u64{3} << 13;
    inline constexpr u32 user_fp_register_count = 32;

    /// Selects what the exit path does with the return image.
    enum class return_mode : u64 {
        ordinary  = 0,
        signal    = 1,
        sigreturn = 2,
    };

    /// Return-side register image of a ring-3 caller on RISC-V.  The generic
    /// code only selects a return path or adopts a signal context; the entry
    /// owns the byte layout.
    class syscall_return {
        public:
        // Integer prefix copied by the syscall/signal ABI. FP state follows
        // this prefix in the in-kernel syscall_return object.
        static constexpr usz bytes = 32 * sizeof(u64);

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u64>(mode);
        }

        return_mode mode() const noexcept {
            return static_cast<return_mode>(raw_.mode);
        }

        u64 stack_pointer() const noexcept {
            return raw_.sp;
        }

        /// The user thread pointer this image carries.  RISC-V restores x4
        /// (tp) from the trap frame on return, so a thread resuming its own
        /// frame (execve) publishes new TLS through the image, not a live
        /// register write.
        u64 thread_pointer() const noexcept {
            return raw_.tp;
        }

        void set_thread_pointer(u64 tp) noexcept {
            raw_.tp = tp;
        }

        void set_resume_point(u64 sepc, u64 sp, u64 sstatus) noexcept {
            raw_.sepc    = sepc;
            raw_.sp      = sp;
            raw_.sstatus = sstatus;
            raw_.sstatus = (raw_.sstatus & ~sstatus_fs_mask) | sstatus_fs_initial;

            for (u64& value : f_) {
                value = 0;
            }

            fcsr_ = 0;
        }

        void enter_signal(u64 handler, u64 stack, u64 signo, u64 info, u64 context,
                          u64 restorer) noexcept {
            raw_.mode = static_cast<u64>(return_mode::signal);
            raw_.a[0] = signo;
            raw_.a[1] = info;
            raw_.a[2] = context;
            raw_.a[3] = 0;
            raw_.a[4] = 0;
            raw_.a[5] = 0;
            raw_.sepc = handler;
            raw_.sp   = stack;
            // sret returns to U-mode (SPP=0) with interrupts open (SPIE=1).
            raw_.sstatus = (u64{1} << 5) | sstatus_fs_dirty;

            for (u64& value : raw_.callee) {
                value = 0;
            }

            for (u64& value : raw_.t) {
                value = 0;
            }

            // The handler returns through ra to the restorer trampoline.
            raw_.ra = restorer;
        }

        i64 restore_signal(const void* storage) noexcept {
            if (storage == nullptr)
                return -1;

            raw_      = *static_cast<const layout*>(storage);
            raw_.mode = static_cast<u64>(return_mode::sigreturn);

            const auto* saved =
                static_cast<const astia_riscv64_signal_context_t*>(storage);

            for (u64 index = 0; index < 32; ++index) {
                f_[index] = saved->f[index];
            }

            fcsr_ = saved->fcsr & 0xff;

            // The context is user-supplied: a resumed user image never
            // returns to S-mode or carries S-mode-only overrides. Its FP
            // state was copied into f_ above and is enabled for restoration.
            raw_.sstatus &= ~(u64{1} << 8);  // SPP
            raw_.sstatus &= ~(u64{1} << 17); // MPRV
            raw_.sstatus &= ~(u64{1} << 18); // SUM
            raw_.sstatus &= ~(u64{1} << 19); // MXR
            raw_.sstatus = (raw_.sstatus & ~sstatus_fs_mask) | sstatus_fs_dirty;

            return static_cast<i64>(raw_.a[0]);
        }

        private:
        struct layout {
            u64 mode;
            u64 a[6]; ///< a0..a5 (return value / syscall arguments).
            u64 sepc;
            u64 sstatus;
            u64 sp;
            u64 callee[12]; ///< s0..s11.
            u64 ra;
            u64 tp;
            u64 gp;
            u64 t[7]; ///< t0..t6.
        };

        static_assert(sizeof(layout) == bytes);
        static_assert(offsetof(layout, mode) == 0);
        static_assert(offsetof(layout, a) == 8);
        static_assert(offsetof(layout, sepc) == 56);
        static_assert(offsetof(layout, sstatus) == 64);
        static_assert(offsetof(layout, sp) == 72);
        static_assert(offsetof(layout, callee) == 80);
        static_assert(offsetof(layout, ra) == 176);
        static_assert(offsetof(layout, tp) == 184);
        static_assert(offsetof(layout, gp) == 192);
        static_assert(offsetof(layout, t) == 200);

        layout raw_{};
        u64    f_[32]{};
        u64    fcsr_ = 0;

        friend user_context caller_image(const syscall_return& image, u64, u64, u64, u64,
                                         u64, u64, u64);
        friend void capture_signal_context(void* storage, const syscall_return& image,
                                           i64 result, u32 blocked, bool alt_stack);
        friend void riscv64_syscall_capture(syscall_return& image, const u64* frame);
        friend void riscv64_syscall_return(syscall_return& image, u64* frame, i64 result);
    };

    static_assert(sizeof(syscall_return) ==
                  syscall_return::bytes + (user_fp_register_count + 1) * sizeof(u64));

    /// Capture the U-mode trap frame into a syscall return image.  sepc is
    /// stored as the post-ecall resume point, so a handler may replace it
    /// with set_resume_point().
    void riscv64_syscall_capture(syscall_return& image, const u64* frame);

    /// Apply a return image to the trap frame (sepc/sstatus/sp/a0-a5/callee).
    void riscv64_syscall_return(syscall_return& image, u64* frame, i64 result);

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
