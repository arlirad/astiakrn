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

    /// Return-side register image of a ring-3 caller on SPARC V9.  The
    /// generic code only selects a return path or adopts a signal context;
    /// the entry owns the byte layout.
    class syscall_return {
        public:
        static constexpr usz bytes = 28 * sizeof(u64);

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u64>(mode);
        }

        return_mode mode() const noexcept {
            return static_cast<return_mode>(raw_.mode);
        }

        u64 stack_pointer() const noexcept {
            return raw_.sp;
        }

        u64 resume_pc() const noexcept {
            return raw_.tpc;
        }

        /// Caller-saved argument slot (0-5 = %o0-%o5).
        u64 argument(u32 index) const noexcept {
            return index < 6 ? raw_.o[index] : 0;
        }

        /// Store the syscall result where the entry restores %o0 from.
        void set_result(i64 value) noexcept {
            raw_.o[0] = static_cast<u64>(value);
        }

        void set_resume_point(u64 tpc, u64 sp, u64 tstate) noexcept {
            raw_.tpc  = tpc;
            raw_.tnpc = tpc + 4;
            // SPARC V9 keeps %o6 2047 bytes below the real stack pointer: the
            // entry crt0 undoes the bias with `add %fp, 0x7ff` before reading
            // argc.  `sp` here is the unbiased initial stack pointer built by
            // the exec stack setup, so apply the same bias the ring-3
            // trampoline applies on first entry.
            raw_.sp     = sp - 0x7ff;
            raw_.tstate = tstate;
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
            raw_.tpc  = handler;
            raw_.tnpc = handler + 4;
            raw_.sp   = stack;
            // Keep the interrupted frame's CWP/ASI: `done` restores them from
            // TSTATE.  Only the mode bits change - alternate globals off,
            // interrupts on, user mode - so a zero TSTATE (CWP 0) must not be
            // written.
            raw_.tstate = (raw_.tstate & ~u64{0x7}) | 0x2;

            for (u64& value : raw_.callee) {
                value = 0;
            }

            raw_.i6 = 0;
            // The handler returns through %i7 + 8; the restorer trampoline
            // must be there, not the usual stack slot.
            raw_.i7 = restorer;
        }

        i64 restore_signal(const void* storage) noexcept {
            if (storage == nullptr)
                return -1;

            raw_      = *static_cast<const layout*>(storage);
            raw_.mode = static_cast<u64>(return_mode::sigreturn);

            // The FP file lives in the versioned extension past the layout;
            // restore it from the full context, not from raw_.
            astia_sparc64_restore_signal_fp(storage);

            return static_cast<i64>(raw_.o[0]);
        }

        private:
        struct layout {
            u64 mode;
            u64 o[6];      ///< %o0..%o5 (return value / syscall arguments).
            u64 tpc;       ///< Resume PC.
            u64 tnpc;      ///< Resume next PC.
            u64 tstate;    ///< Saved trap state (PSTATE, CWP, ASI).
            u64 sp;        ///< %o6 at resume.
            u64 o7;        ///< %o7 at resume (return address of the stub).
            u64 callee[8]; ///< %l0..%l7.
            u64 i6;        ///< %i6 (frame pointer).
            u64 i7;        ///< %i7.
            u64 i[6];      ///< %i0..%i5 (fork restores them in the child).
        };

        static_assert(sizeof(layout) == bytes);

        // ABI pins: traps.S writes and reads this image at the
        // SYSCALL_IMAGE_* offsets in src/arch/sparc64/trap_frame_defs.h.
        // Keep both sides in step.
        static_assert(__builtin_offsetof(layout, mode) == 0x00);
        static_assert(__builtin_offsetof(layout, o) == 0x08);
        static_assert(__builtin_offsetof(layout, tpc) == 0x38);
        static_assert(__builtin_offsetof(layout, tnpc) == 0x40);
        static_assert(__builtin_offsetof(layout, tstate) == 0x48);
        static_assert(__builtin_offsetof(layout, sp) == 0x50);
        static_assert(__builtin_offsetof(layout, o7) == 0x58);
        static_assert(__builtin_offsetof(layout, callee) == 0x60);
        static_assert(__builtin_offsetof(layout, i6) == 0xa0);
        static_assert(__builtin_offsetof(layout, i7) == 0xa8);
        static_assert(__builtin_offsetof(layout, i) == 0xb0);
        static_assert(bytes == 0xe0);

        layout raw_{};

        friend user_context caller_image(const syscall_return& image, u64, u64, u64, u64,
                                         u64, u64, u64);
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
