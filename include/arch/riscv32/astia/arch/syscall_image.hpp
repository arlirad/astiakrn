#pragma once

#include <astia/common.hpp>

#include <concepts>

namespace astia::arch {
    class user_context;

    /// 32-bit registers carry signed and unsigned syscall arguments alike:
    /// sign extension is the correct 64-bit image for negative ints and
    /// offsets (lseek, exit status, -1 pids) and leaves user pointers
    /// (< 0x80000000) unchanged.
    constexpr i64 sign_extend_argument(u32 value) {
        return static_cast<i64>(static_cast<i32>(value));
    }

    /// Selects what the exit path does with the return image.
    enum class return_mode : u64 {
        ordinary  = 0,
        signal    = 1,
        sigreturn = 2,
    };

    /// Return-side register image of a ring-3 caller on RISC-V 32-bit.  The
    /// generic code only selects a return path or adopts a signal context;
    /// the entry owns the byte layout.  Registers are one XLEN wide.
    class syscall_return {
        public:
        static constexpr usz bytes = 34 * sizeof(u32);

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u32>(mode);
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
            raw_.tp = static_cast<u32>(tp);
        }

        void set_resume_point(u64 sepc, u64 sp, u64 sstatus) noexcept {
            raw_.sepc    = static_cast<u32>(sepc);
            raw_.sp      = static_cast<u32>(sp);
            raw_.sstatus = static_cast<u32>(sstatus);
        }

        void enter_signal(u64 handler, u64 stack, u64 signo, u64 info, u64 context,
                          u64 restorer) noexcept {
            raw_.mode = static_cast<u32>(return_mode::signal);
            raw_.a[0] = static_cast<u32>(signo);
            raw_.a[1] = static_cast<u32>(info);
            raw_.a[2] = static_cast<u32>(context);

            for (u32 index = 3; index < 8; ++index) {
                raw_.a[index] = 0;
            }

            raw_.sepc = static_cast<u32>(handler);
            raw_.sp   = static_cast<u32>(stack);
            // sret returns to U-mode (SPP=0) with interrupts open (SPIE=1).
            raw_.sstatus = u32{1} << 5;

            for (u32& value : raw_.callee) {
                value = 0;
            }

            for (u32& value : raw_.t) {
                value = 0;
            }

            // The handler returns through ra to the restorer trampoline.
            raw_.ra = static_cast<u32>(restorer);
        }

        i64 restore_signal(const void* storage) noexcept {
            if (storage == nullptr)
                return -1;

            raw_      = *static_cast<const layout*>(storage);
            raw_.mode = static_cast<u32>(return_mode::sigreturn);

            return static_cast<i64>(static_cast<long>(raw_.a[0]));
        }

        private:
        struct layout {
            u32 mode;
            u32 a[8]; ///< a0..a7 (return value / syscall arguments).
            u32 sepc;
            u32 sstatus;
            u32 sp;
            u32 callee[12]; ///< s0..s11.
            u32 ra;
            u32 tp;
            u32 gp;
            u32 t[7]; ///< t0-t6 (x5, x6, x7, x28-x31).
        };

        static_assert(sizeof(layout) == bytes);

        layout raw_{};

        friend user_context caller_image(const syscall_return& image, u64, u64, u64, u64,
                                         u64, u64, u64);
        friend void capture_signal_context(void* storage, const syscall_return& image,
                                           i64 result, u32 blocked, bool alt_stack);
        friend void riscv32_syscall_return(syscall_return& image, u32* frame, i64 result);
        friend void riscv32_syscall_capture(syscall_return& image, const u32* frame);
    };

    static_assert(sizeof(syscall_return) == syscall_return::bytes);

    /// Apply a return image to the Sv32 trap frame: sepc at slot 32,
    /// sstatus at 33, a0-a5 at 10..15, sp at 2, ra at 1, tp at 4, s0-s11 at
    /// 8, 9 and 18..27.
    void riscv32_syscall_return(syscall_return& image, u32* frame, i64 result);

    /// Capture the U-mode trap frame into the return image at syscall entry,
    /// with sepc as the post-ecall resume point.  The dispatcher may then
    /// rewrite the resume point (execve) before the return path applies it.
    void riscv32_syscall_capture(syscall_return& image, const u32* frame);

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
