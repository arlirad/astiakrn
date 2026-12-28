#include "context.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/log.hpp>

#include "trap_frame_defs.h"

namespace astia::arch {
    namespace {
        constexpr u32 context_pool_size = 8;

        context pool[context_pool_size]{};
        bool    used[context_pool_size]{};

        // One save context per CPU.  The exec entry switches to the thread's
        // own context while this one absorbs the abandoned kernel
        // continuation, so it must never be shared between CPUs.
        context* exec_save_contexts[platform::max_cpu_count]{};

        // %sp sits 2047 bytes below the stack top (the V9 bias) and the entry
        // window keeps its 128-byte save area below that, so a trap entry
        // stack pointer is top - 0x87f.  A user stack pointer has the bias
        // removed before the trampoline, which applies it itself.
        constexpr u64 stack_bias              = 0x7ff;
        constexpr u64 entry_window_save_area  = 0x80;
        constexpr u64 trap_stack_entry_offset = stack_bias + entry_window_save_area;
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

    // Pointer to the running context's spill LIFO (defined in traps.S).
    extern "C" spill_state* active_spill_state;
    // Live floating-point file snapshot (defined in context.S).
    extern "C" void astia_sparc64_context_snapshot_fp(context* value);
    // First entry of a forked user context (defined in traps.S).
    extern "C" void astia_sparc64_fork_entry();

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        if (value == nullptr || kernel_stack_top == 0 || image == nullptr)
            return false;

        constexpr u64 image_bytes = syscall_return::bytes;
        const u64     slot        = (kernel_stack_top - image_bytes) & ~u64{15};

        if (slot == 0 || slot >= kernel_stack_top)
            return false;

        auto*       destination = reinterpret_cast<u8*>(slot);
        const auto* source      = static_cast<const u8*>(image->data());

        for (usz index = 0; index < image_bytes; ++index) {
            destination[index] = source[index];
        }

        // The child's ring must be exactly the parent's: FLUSHW empties the
        // live ring into the running context's LIFO, which is copied whole.
        // The parent keeps running and refills from the same LIFO, exactly as
        // it would after a real switch.
        __asm__ volatile("flushw" ::: "memory");

        *value = context{};

        astia_sparc64_context_snapshot_fp(value);

        if (active_spill_state != nullptr)
            value->spill = *active_spill_state;

        const auto* words = reinterpret_cast<const u64*>(destination);

        const u64 tstate = words[SYSCALL_IMAGE_TSTATE / sizeof(u64)];

        // The switch selects this window before loading it, then enters the
        // trampoline.  %o6 carries the image address to that trampoline.
        value->sp  = slot;
        value->pc  = reinterpret_cast<u64>(&astia_sparc64_fork_entry) - 8;
        value->cwp = tstate & 0x7;
        value->restore_window_state = 1;

        __builtin_memcpy(&value->l0, destination + SYSCALL_IMAGE_CALLEE, 8 * sizeof(u64));
        __builtin_memcpy(&value->i0, destination + SYSCALL_IMAGE_I0, 6 * sizeof(u64));

        value->i6 = words[SYSCALL_IMAGE_I6 / sizeof(u64)];
        value->i7 = words[SYSCALL_IMAGE_I7 / sizeof(u64)];

        return true;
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

        // Enter the new image through the first-entry trampoline instead of
        // replaying the ta image: an async door can resume in an arbitrary
        // window, and the ta return path cannot rebuild the ring from there
        // (astiakrn#1114).  The switch saves the abandoned kernel
        // continuation into a per-CPU save context and loads this thread's
        // context, prepared as a fresh ring-3 entry.
        const u32 cpu = cpu::current_index();

        if (cpu >= platform::max_cpu_count) {
            log::error("exec entry: bad cpu index %d, keeping the ta image",
                       static_cast<int>(cpu));

            return;
        }

        if (exec_save_contexts[cpu] == nullptr)
            exec_save_contexts[cpu] = context_create();

        if (exec_save_contexts[cpu] == nullptr) {
            log::error("exec entry: no save context, keeping the ta image");

            return;
        }

        context* self = const_cast<context*>(value);

        u64 stack_pointer = 0;

        __asm__ volatile("mov %%sp, %0" : "=r"(stack_pointer));

        // The image stores the biased %o6 (rsp - 0x7ff) for the ta return; the
        // trampoline applies the ABI bias itself, so it wants the unbiased
        // stack pointer.
        if (!context_prepare_user(self, stack_pointer + trap_stack_entry_offset,
                                  image.stack_pointer() + stack_bias, image.resume_pc(),
                                  value->tp)) {
            log::error("exec entry: context prepare failed, keeping the ta image");

            return;
        }

        context_switch(exec_save_contexts[cpu], self);
    }

    u64 user_context::stack_pointer() const noexcept {
        return reinterpret_cast<const u64*>(storage_)[SYSCALL_IMAGE_SP / sizeof(u64)];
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
        user_context result;

        *reinterpret_cast<decltype(image.raw_)*>(result.data()) = image.raw_;

        return result;
    }
} // namespace astia::arch
