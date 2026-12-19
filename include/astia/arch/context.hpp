#pragma once

#include <astia/arch/signal.hpp>
#include <astia/common.hpp>

namespace astia::arch {
    /// Opaque architecture-owned execution context.  The selected
    /// architecture defines its register layout and allocates it.
    struct context;

    /// Store the thread pointer in `value`'s saved register image.  This
    /// never touches the live register: the value is installed when the
    /// context is switched in, or explicitly by context_activate_fs_base.
    void context_set_fs_base(context* value, u64 fs_base);

    /// Install the thread pointer for a thread that resumes its saved user
    /// frame directly instead of switching contexts (execve), so the value
    /// must reach whatever the return path restores.  `value` is the
    /// currently running thread's context; `image` is the syscall return
    /// image the entry will apply to that frame.
    ///
    /// Ports with a live TLS register write it from `value`.  Ports whose
    /// thread pointer travels in the trap frame update `image`, and their
    /// return path applies it.  A port whose return path does not consume the
    /// image yet documents that and leaves this a no-op.
    void context_activate_fs_base(const context* value, syscall_return& image);

    /// Clear the hardware floating-point state at an exec boundary: both the
    /// live registers and `value`'s saved image.  Without it the new image
    /// can read the previous image's FP registers (an information leak across
    /// a setuid exec).  Weak: ports with FP state define it, the others leave
    /// it null and are a no-op.
    void context_reset_fp(context* value) __attribute__((weak));

    /// Upper bound on a port's resumable user-context image.  Generic code
    /// owns an opaque buffer of this size; the port asserts its own layout
    /// fits, so no generic TU needs the register layout.
    inline constexpr usz max_user_context_bytes = 512;

    /// Exact size of the port's resumable user-context image.
    usz user_context_bytes();

    /// Register image of a ring-3 caller at syscall time.  The arch
    /// syscall entry packs it from its frame; fork hands it to
    /// context_prepare_fork so the child resumes exactly where the
    /// parent sat.  The storage is opaque; generic code only reads the
    /// stack pointer.
    class user_context {
        public:
        void* data() noexcept {
            return storage_;
        }

        const void* data() const noexcept {
            return storage_;
        }

        u64 stack_pointer() const noexcept;

        private:
        alignas(16) u8 storage_[max_user_context_bytes]{};
    };

    /// The caller's own state out of a syscall return image and the six
    /// argument registers captured at entry, in the form a context is
    /// prepared from: what fork hands the child so it returns from the
    /// syscall exactly where the parent sat.
    user_context caller_image(const syscall_return& image, u64 rdi, u64 rsi, u64 rdx,
                              u64 r10, u64 r8, u64 r9, u64 fs_base);

    /// Control flags a syscall-resumed user image starts with (x86 RFLAGS,
    /// AArch64 SPSR).  Exec's resume point uses the port's value.
    u64 user_resume_flags();

    context* context_create();
    bool     context_prepare_kernel(context*, u64 stack_top, u64 entry);
    bool     context_prepare_user(context*, u64 kernel_stack_top, u64 user_stack_top,
                                  u64 entry, u64 fs_base);
    /// Prepare a new user thread at `entry` with its first argument in
    /// the ABI's %rdi.  The architecture uses a callee-saved staging
    /// register while entering the synthetic iretq frame.
    bool context_prepare_user_start(context*, u64 kernel_stack_top, u64 user_stack_top,
                                    u64 entry, u64 fs_base, u64 argument0, u64 argument1);
    /// Prepare `value` to enter ring 3 exactly where a forked parent
    /// sat inside its syscall: the register image, thread pointer, and
    /// FP/SSE state are the parent's, and the child's fork() return value
    /// reads 0.  The caller supplies the kernel stack the
    /// resume trampoline builds its iretq frame on.
    bool context_prepare_fork(context*, u64 kernel_stack_top, const user_context* image);
    void context_destroy(context*);

    /// Opaque token identifying one claim of a context.  A port that can
    /// hand the same address out again uses it to tell an old owner from a
    /// new one; ports without ownership tracking leave it zero.
    using context_token = u64;

    /// Optional ownership hooks for ports with recyclable contexts.  The
    /// generic thread code captures the token right after context_create()
    /// and presents it at destruction, falling back to context_destroy()
    /// when the port does not define them.  Weak so every other port keeps
    /// its one-argument destroy.
    extern "C" context_token astia_context_claim_token(const context*)
        __attribute__((weak));
    extern "C" bool astia_context_destroy_owned(context*, context_token)
        __attribute__((weak));

    /// Mark a context that will never resume (a thread that finished inside a
    /// trap).  Ports that keep trap state in the context clear it here so the
    /// stack-lifetime invariant stays meaningful.  Only defined by ports that
    /// need it, and only called from those ports.
    void context_abandon(context*);

    /// Whether finish() must abandon the exiting context before its final
    /// switch.  True on ports that keep the trap nesting depth in the context
    /// (SPARC V8, MIPS): the thread exits from inside its trap, so its last
    /// switch-out would otherwise park a non-zero depth in a context that
    /// never resumes.  Ports whose trap state is not in the context leave it
    /// false and never call context_abandon.
    inline constexpr bool context_abandon_needed =
#if defined(__mips__) || \
    (defined(__sparc__) && !defined(__sparc_v9__) && !defined(__arch64__))
        true;
#else
        false;
#endif

    extern "C" void context_switch(context* old_context, const context* next_context);
} // namespace astia::arch
