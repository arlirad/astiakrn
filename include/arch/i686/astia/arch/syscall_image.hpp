#pragma once

#include <astia/arch/signal_context.h>
#include <astia/common.hpp>

#include <concepts>

// 32-bit x86 return-side register image (ILP32 companion of the x86_64
// header).  The i386 trap convention returns through iret with the value in
// eax; signal delivery builds its arguments into a user-stack frame rather
// than passing them in registers, so enter_signal records them here for the
// user-return path (apply_to) to place.

namespace astia::arch {
    struct interrupt_frame;

    /// Selects what the exit path does with the return image.  These are
    /// return paths, not error codes: the ordinary result travels separately
    /// in the register the C door returns to the entry.
    enum class return_mode : u64 {
        /// Restore the interrupted user context as-is.
        ordinary = 0,
        /// Deliver a pending signal before returning to ring 3.
        signal = 1,
        /// Restore the saved image from sigreturn.
        sigreturn = 2,
    };

    /// Return-side register image of a ring-3 caller.  The register data is
    /// private: generic code only selects a return path or asks the port to
    /// adopt a signal context.
    class syscall_return {
        public:
        static constexpr usz bytes = 16 * sizeof(u32);

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u32>(mode);
        }

        return_mode mode() const noexcept {
            return static_cast<return_mode>(raw_.mode);
        }

        /// Stack pointer the interrupted context will resume on.
        u64 stack_pointer() const noexcept {
            return raw_.esp;
        }

        /// Instruction pointer the interrupted context will resume at.
        u64 instruction_pointer() const noexcept {
            return raw_.eip;
        }

        /// Flags the interrupted context will resume with.
        u64 flags() const noexcept {
            return raw_.eflags;
        }

        /// Record the interrupted caller image at entry, before dispatch.
        /// The callee-saved registers are the ones a signal handler must see
        /// restored after sigreturn; eax is the syscall result, not the
        /// caller's value, so it is left to the exit path.
        void capture(u64 eip, u64 esp, u64 eflags, u64 ebx, u64 ecx, u64 edx, u64 esi,
                     u64 edi, u64 ebp) noexcept {
            raw_.eip    = static_cast<u32>(eip);
            raw_.esp    = static_cast<u32>(esp);
            raw_.eflags = static_cast<u32>(eflags);
            raw_.ebx    = static_cast<u32>(ebx);
            raw_.ecx    = static_cast<u32>(ecx);
            raw_.edx    = static_cast<u32>(edx);
            raw_.esi    = static_cast<u32>(esi);
            raw_.edi    = static_cast<u32>(edi);
            raw_.ebp    = static_cast<u32>(ebp);
        }

        /// Redirect the exit path to a new user image (execve).
        void set_resume_point(u64 eip, u64 esp, u64 eflags) noexcept {
            raw_.eip    = static_cast<u32>(eip);
            raw_.esp    = static_cast<u32>(esp);
            raw_.eflags = static_cast<u32>(eflags);
        }

        /// Redirect the exit path at `handler` on `stack` with the signal
        /// handler's arguments, discarding the interrupted caller image.
        void enter_signal(u64 handler, u64 stack, u64 signo, u64 info, u64 context,
                          u64 restorer) noexcept {
            raw_.mode = static_cast<u32>(return_mode::signal);
            raw_.eip  = static_cast<u32>(handler);
            raw_.esp  = static_cast<u32>(stack);

            raw_.signo    = static_cast<u32>(signo);
            raw_.info     = static_cast<u32>(info);
            raw_.context  = static_cast<u32>(context);
            raw_.restorer = static_cast<u32>(restorer);

            raw_.eax = 0;
            raw_.ebx = 0;
            raw_.ecx = 0;
            raw_.edx = 0;
            raw_.esi = 0;
            raw_.edi = 0;
            raw_.ebp = 0;
        }

        /// Replace the image from an opaque saved signal context (as produced
        /// by `capture_signal_context`) and mark the exit path as a
        /// sigreturn.  Returns the resumed return value.
        i64 restore_signal(const void* storage) noexcept {
            const auto& saved = *static_cast<const astia_i686_signal_context_t*>(storage);

            raw_.mode   = static_cast<u32>(return_mode::sigreturn);
            raw_.eax    = saved.eax;
            raw_.ebx    = saved.ebx;
            raw_.ecx    = saved.ecx;
            raw_.edx    = saved.edx;
            raw_.esi    = saved.esi;
            raw_.edi    = saved.edi;
            raw_.ebp    = saved.ebp;
            raw_.eip    = saved.eip;
            raw_.esp    = saved.esp;
            raw_.eflags = saved.eflags;

            astia_i686_restore_signal_fp(storage);

            return static_cast<i64>(static_cast<i32>(saved.eax));
        }

        /// Apply the image to the int 0x80 interrupt frame after dispatch.
        /// An ordinary return only redirects the resume point and stores
        /// `result` in eax; signal entry writes the cdecl handler argument
        /// block at the delivered stack and switches the frame to the
        /// handler; sigreturn restores the complete interrupted context.
        void apply_to(interrupt_frame& frame, i64 result) noexcept;

        private:
        /// The asm contract.  mode is at offset zero because the entry tests
        /// it there; the rest is the interrupted register image plus the
        /// pending signal frame description.
        struct layout {
            u32 mode;
            u32 eax, ebx, ecx, edx, esi, edi, ebp;
            u32 eip, eflags, esp;
            u32 signo, info, context, restorer;
            u32 reserved;
        };

        static_assert(sizeof(layout) == bytes);
        static_assert(__builtin_offsetof(layout, mode) == 0);

        layout raw_{};

        friend void capture_signal_context(void* storage, const syscall_return& image,
                                           i64 result, u32 blocked, bool alt_stack);
    };

    static_assert(sizeof(syscall_return) == syscall_return::bytes);

    /// Operations the generic exit path needs from the port's return image.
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
