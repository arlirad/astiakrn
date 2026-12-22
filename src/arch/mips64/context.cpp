#include "context.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/mips/cp0.hpp>
#include <astia/arch/syscall_image.hpp>

extern "C" void astia_mips64_context_bootstrap();
extern "C" void astia_mips64_user_bootstrap();
extern "C" void astia_mips64_user_fork_bootstrap();

// A kernel entry point is not supposed to return.  The bring-up stage has no
// scheduler to retire the context into, so park the CPU.
extern "C" [[noreturn]] void astia_mips64_context_returned() {
    while (true) {
        __asm__ volatile("wait");
    }
}

namespace astia::arch {
    extern "C" u32 astia_mips64_fpu_present = 1;

    namespace {
        constexpr usz context_pool_size = 16;

        context context_pool[context_pool_size];
        bool    context_used[context_pool_size]{};
    } // namespace

    context* context_create() {
        for (usz index = 0; index < context_pool_size; ++index) {
            if (!context_used[index]) {
                context_used[index] = true;
                context_pool[index] = context{};

                return &context_pool[index];
            }
        }

        return nullptr;
    }

    void context_abandon(context* value) {
        if (value != nullptr)
            value->trap_depth = 0;
    }

    void context_destroy(context* value) {
        if (value == nullptr)
            return;

        const auto base = reinterpret_cast<u64>(&context_pool[0]);
        const auto slot = reinterpret_cast<u64>(value);

        if (slot < base || slot >= base + sizeof context_pool ||
            (slot - base) % sizeof(context) != 0)
            return;

        // Stack-lifetime invariant: a thread's kernel stack is released only
        // after its context is destroyed, and no suspended trap frame may
        // still point into it.
        if (value->trap_depth != 0)
            __builtin_trap();

        context_used[(slot - base) / sizeof(context)] = false;
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        return context_prepare_kernel_entry(value, stack_top, entry, 0);
    }

    namespace {
        constexpr u32 config3_ulri = 1u << 13;

        u32 read_config3() {
            u32 value = 0;

            __asm__ volatile("mfc0 %0, $16, 3" : "=r"(value));

            return value;
        }
    } // namespace

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        // clang's MIPS codegen hardcodes "rdhwr $3, $29" for every __thread
        // access (errno is _Thread_local), so a CPU without Config3.ULRI
        // cannot run TLS userspace at all.  Refuse instead of trapping later;
        // QEMU Malta should use -cpu P5600 (or I7200).
        if ((read_config3() & config3_ulri) == 0)
            return false;

        *value = context{};

        value->s0 = entry;
        value->s1 = user_stack_top;
        value->s2 = fs_base;
        value->s3 = argument0;
        value->s4 = argument1;
        value->sp = kernel_stack_top & ~static_cast<u64>(0xf);
        value->ra = reinterpret_cast<u64>(&astia_mips64_user_bootstrap);

        return true;
    }

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        return context_prepare_user_start(value, kernel_stack_top, user_stack_top, entry,
                                          fs_base, 0, 0);
    }

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        if (value == nullptr || image == nullptr)
            return false;

        constexpr usz image_words = 26;
        constexpr usz image_bytes = image_words * sizeof(u64);
        constexpr usz guard_bytes = 64;

        const u64 stack = kernel_stack_top & ~static_cast<u64>(0xf);

        if (stack < image_bytes + guard_bytes)
            return false;

        // Stage the parent image at the top of the child's kernel stack and
        // leave the stack pointer below it for any interrupt taken before
        // the trampoline erets.
        auto* staged =
            reinterpret_cast<u64*>((stack - image_bytes) & ~static_cast<u64>(0xf));

        const auto* source = static_cast<const u64*>(image->data());

        for (usz index = 0; index < image_words; ++index) {
            staged[index] = source[index];
        }

        *value = context{};

        // The parent is running: its CP1 state is live, not in the context.
        context_save_fp(value);

        value->s0 = reinterpret_cast<u64>(staged);
        value->sp =
            (reinterpret_cast<u64>(staged) - guard_bytes) & ~static_cast<u64>(0xf);
        value->ra = reinterpret_cast<u64>(&astia_mips64_user_fork_bootstrap);

        // gp is not part of the staged n64 image and the kernel never uses it,
        // so it still holds the parent's user global pointer here: hand it to
        // the child, which resumes PIC user code (e.g. the libc fork child
        // path) that loads from the GOT.  A zeroed context would leave the
        // child loading through gp == 0.
        u64 parent_gp;

        __asm__ volatile("move %0, $28" : "=r"(parent_gp));

        value->gp = parent_gp;

        return true;
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->userlocal = fs_base;
    }

    void context_activate_fs_base(const context* value, syscall_return& image) {
        if (value == nullptr)
            return;

        // UserLocal (CP0 4, select 2) is the MIPS64 TLS thread pointer.  It
        // is restored from the trap frame on return, so the image must carry
        // the new value as well as the live register: execve resumes the
        // saved frame without a context switch.
        image.set_userlocal(value->userlocal);

        __asm__ volatile("mtc0 %0, $4, 2" : : "r"(value->userlocal) : "memory");
        __asm__ volatile("ehb");
    }

    u64 user_resume_flags() {
        // EXL stays set: ERET clears it and enters user mode.
        return mips::cp0::status_user_entry;
    }

    u64 user_context::stack_pointer() const noexcept {
        // Word 11 of the n64 image: mode, v0, v1, a0-a3, arg4, arg5, epc,
        // status, sp, ...
        const auto* words = reinterpret_cast<const u64*>(storage_);

        return words[11];
    }

    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument) {
        *value = context{};

        // A fresh context runs in kernel mode with interrupts masked, but it
        // must keep the platform's interrupt mask lines: the idle thread is
        // entered this way, and with Status.IM cleared the timer interrupt
        // could never leave the halt below it (the clock freezes and every
        // park sleep stalls forever - #951).
        u32 status = 0;

        __asm__ volatile("mfc0 %0, $12" : "=r"(status));

        value->s0     = entry;
        value->s1     = argument;
        value->sp     = stack_top & ~static_cast<u64>(0xf);
        value->ra     = reinterpret_cast<u64>(&astia_mips64_context_bootstrap);
        value->status = status & mips::cp0::status_im_mask;

        return true;
    }
} // namespace astia::arch
