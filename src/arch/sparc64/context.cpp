#include "context.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/syscall_image.hpp>

namespace astia::arch {
    namespace {
        constexpr u32 context_pool_size = 8;

        context pool[context_pool_size]{};
        bool    used[context_pool_size]{};
    } // namespace

    context* context_create() {
        for (u32 index = 0; index < context_pool_size; ++index) {
            if (used[index])
                continue;

            used[index] = true;
            pool[index] = context{};

            return &pool[index];
        }

        return nullptr;
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        if (value == nullptr || stack_top == 0 || entry == 0)
            return false;

        *value = context{};
        // 64-bit ABI: %sp carries the 2047 bias plus the entry window's
        // 128-byte save area.
        value->sp = stack_top - 0x87f;
        // context_switch resumes with `jmpl %o7 + 8`.
        value->pc = entry - 8;

        return true;
    }

    // Ring-3 entry: the prepared context resumes in a trampoline that builds
    // the user return state (TPC/TNPC/TSTATE) at trap level 1 and returns with
    // `done`, which honours PSTATE.PRIV from TSTATE.  The user window is the
    // current one: `done` does not rotate CWP, so the window the trampoline
    // runs in is the window the user starts in.

    extern "C" void astia_sparc64_user_entry();

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        if (value == nullptr || kernel_stack_top == 0 || user_stack_top == 0 ||
            entry == 0)
            return false;

        *value    = context{};
        value->sp = kernel_stack_top - 0x87f;
        value->pc = reinterpret_cast<u64>(astia_sparc64_user_entry) - 8;
        value->i0 = entry;
        value->i1 = user_stack_top;
        // %g7 is the userspace thread pointer (TLS variant I); the trampoline
        // installs it in the caller's global bank.
        value->i4 = fs_base;

        return true;
    }

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        if (!context_prepare_user(value, kernel_stack_top, user_stack_top, entry,
                                  fs_base))
            return false;

        value->i2 = argument0;
        value->i3 = argument1;

        return true;
    }

    bool context_prepare_fork(context*, u64, const user_context*) {
        return false;
    }

    void context_destroy(context* value) {
        for (u32 index = 0; index < context_pool_size; ++index) {
            if (&pool[index] == value) {
                used[index] = false;
                pool[index] = context{};
            }
        }
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        // SPARC V9 keeps the thread pointer in %g7; the saved value travels
        // with the context and is installed by context_activate_fs_base or
        // the ring-3 trampoline.
        if (value != nullptr)
            value->tp = fs_base;
    }

    // %g7 lives in the caller's global bank (AG0), while a trap runs with the
    // alternate globals (AG1): the helper flips PSTATE.AG around the write.
    extern "C" void astia_sparc64_set_user_tp(u64 tp);

    void context_activate_fs_base(const context* value, syscall_return& image) {
        if (value == nullptr)
            return;

        // execve resumes the caller's saved frame directly, so the thread
        // pointer must be in %g7 before the ta return swaps the bank back.
        astia_sparc64_set_user_tp(value->tp);

        // TEMP: enter through the trampoline with a scratch save context.
        context*        self    = const_cast<context*>(value);
        static context* scratch = context_create();

        if (scratch == nullptr)
            return;

        u64 stack_pointer = 0;
        __asm__ volatile("mov %%sp, %0" : "=r"(stack_pointer));

        // The image stores the biased %o6 (rsp - 0x7ff) for the ta return; the
        // trampoline applies the ABI bias itself, so it wants the unbiased
        // stack pointer.
        if (!context_prepare_user(self, stack_pointer + 0x87f,
                                  image.stack_pointer() + 0x7ff, image.resume_pc(),
                                  value->tp))
            return;

        context_switch(scratch, self);
    }

    u64 user_context::stack_pointer() const noexcept {
        return 0;
    }

    u64 user_resume_flags() {
        // The TSTATE of the user frame the syscall interrupted: `done` restores
        // CWP/PSTATE/ASI from it, so a resume image must carry the same value
        // (with PRIV clear) rather than a zero that would rotate CWP to zero.
        u64 tstate = 0;

        __asm__ volatile("rdpr %%tstate, %0" : "=r"(tstate));

        return tstate & ~u64{0x4};
    }

    // The generic syscall door (src/sys/arch_syscall.cpp).  Declared here with
    // the C ABI the entry uses; the arch layer does not include sys internals.
    extern "C" i64 astia_syscall_dispatch(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4,
                                          u64 a5, syscall_return* image);

    // C half of the ta entry in traps.S: the assembly saved the caller's
    // window in the image and passes the call number and the image pointer.
    // The result is written back into the image's %o0 slot, which the
    // assembly restores before `done`.
    extern "C" i64 astia_sparc64_syscall_dispatch(u64 nr, syscall_return* image) {
        if (image == nullptr)
            return -14; // -EFAULT

        const i64 result = astia_syscall_dispatch(
            nr, image->argument(0), image->argument(1), image->argument(2),
            image->argument(3), image->argument(4), image->argument(5), image);

        image->set_result(result);

        return result;
    }

    user_context caller_image(const syscall_return& image, u64, u64, u64, u64, u64, u64,
                              u64) {
        (void) image;

        return {};
    }
} // namespace astia::arch
