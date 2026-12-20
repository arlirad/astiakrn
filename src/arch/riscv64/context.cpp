#include "context.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/tls.hpp>

extern "C" void astia_riscv64_context_bootstrap();
extern "C" void astia_riscv64_context_returned();
extern "C" void astia_riscv64_user_start();
extern "C" void astia_riscv64_user_fork_bootstrap();

namespace astia::arch {
    namespace {
        constexpr u32 context_pool_size = 8;

        context context_pool[context_pool_size]{};
        bool    context_used[context_pool_size]{};

        // RISC-V TLS is variant I with tp one past the TCB: the loader keeps
        // the TCB start as the process TLS base and lays the static image out
        // at base + lead.  Program the architectural thread pointer (the
        // image start) rather than the TCB start, or the TCB self word
        // aliases the first TLS variable.
        u64 user_thread_pointer(u64 tls_base) {
            if (tls_base == 0)
                return 0;

            return tls_base + tls_thread_pointer_offset();
        }
    } // namespace

    context* context_create() {
        for (u32 index = 0; index < context_pool_size; ++index) {
            if (context_used[index])
                continue;

            context_used[index] = true;
            context_pool[index] = context{};

            return &context_pool[index];
        }

        return nullptr;
    }

    void context_destroy(context* value) {
        if (value == nullptr)
            return;

        for (u32 index = 0; index < context_pool_size; ++index) {
            if (&context_pool[index] == value) {
                context_used[index] = false;

                return;
            }
        }
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        if (value == nullptr || stack_top == 0 || entry == 0)
            return false;

        *value    = context{};
        value->sp = stack_top;
        value->ra = reinterpret_cast<u64>(&astia_riscv64_context_bootstrap);
        value->s0 = entry;

        return true;
    }

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        return context_prepare_user_start(value, kernel_stack_top, user_stack_top, entry,
                                          fs_base, 0, 0);
    }

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        if (value == nullptr || kernel_stack_top == 0 || user_stack_top == 0 ||
            entry == 0)
            return false;

        *value    = context{};
        value->sp = kernel_stack_top;
        value->ra = reinterpret_cast<u64>(&astia_riscv64_user_start);
        value->s0 = entry;
        value->s1 = user_stack_top;
        value->s2 = argument0;
        value->s3 = argument1;
        value->s4 = user_thread_pointer(fs_base);
        value->tp = user_thread_pointer(fs_base);

        return true;
    }

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        if (value == nullptr || kernel_stack_top == 0 || image == nullptr)
            return false;

        const u64 image_bytes = sizeof(user_image);
        const u64 image_base  = (kernel_stack_top - image_bytes) & ~u64{15};

        if (image_base == 0 || image_base >= kernel_stack_top)
            return false;

        auto* copy = reinterpret_cast<user_image*>(image_base);

        *copy = *reinterpret_cast<const user_image*>(image->data());

        *value    = context{};
        value->sp = kernel_stack_top;
        value->ra = reinterpret_cast<u64>(&astia_riscv64_user_fork_bootstrap);
        value->s0 = image_base;

        return true;
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->tp = user_thread_pointer(fs_base);

        // In S-mode tp is this hart's per-CPU index while the kernel runs;
        // the saved user thread pointer lives in the trap frame (x4) and in
        // user images.  context_switch() therefore does not switch tp: the
        // field stored here is only consumed by the first-entry bootstrap
        // (astia_riscv64_user_start loads s4 into tp).  execve resumes its
        // own frame without switching, which is why
        // context_activate_fs_base() updates the return image instead.
    }

    void context_activate_fs_base(const context* value, syscall_return& image) {
        if (value == nullptr)
            return;

        // trap.S restores x4 from the frame, so the new thread pointer must
        // travel through the image the syscall return path applies.
        image.set_thread_pointer(value->tp);
    }

    u64 user_resume_flags() {
        // sret to U-mode (SPP=0) with interrupts open (SPIE=1) and an
        // initialized, zeroed FP image (FS=Initial).
        return (u64{1} << 5) | sstatus_fs_initial;
    }

    usz user_context_bytes() {
        return sizeof(user_image);
    }

    u64 user_context::stack_pointer() const noexcept {
        return reinterpret_cast<const user_image*>(storage_)->sp;
    }

    void riscv64_syscall_capture(syscall_return& image, const u64* frame) {
        if (frame == nullptr)
            return;

        constexpr u32 callee_slots[12] = {8, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
        constexpr u32 temp_slots[7]    = {5, 6, 7, 28, 29, 30, 31};

        image.raw_.mode = static_cast<u64>(return_mode::ordinary);

        for (usz index = 0; index < 6; ++index) {
            image.raw_.a[index] = frame[10 + index];
        }

        image.raw_.sepc    = frame[32] + 4;
        image.raw_.sstatus = frame[33];
        image.raw_.sp      = frame[2];
        image.raw_.ra      = frame[1];
        image.raw_.tp      = frame[4];
        image.raw_.gp      = frame[3];

        for (usz index = 0; index < 12; ++index) {
            image.raw_.callee[index] = frame[callee_slots[index]];
        }

        for (usz index = 0; index < 7; ++index) {
            image.raw_.t[index] = frame[temp_slots[index]];
        }

        if ((frame[33] & sstatus_fs_mask) == sstatus_fs_dirty) {
            for (usz index = 0; index < user_fp_register_count; ++index) {
                image.f_[index] = frame[36 + index];
            }

            image.fcsr_ = frame[68];
        }
        else {
            for (u64& value : image.f_) {
                value = 0;
            }

            image.fcsr_ = 0;
        }
    }

    /// Apply a syscall return image to the trap frame: sepc at slot 32,
    /// sstatus at 33, a0-a5 at 10..15, sp at 2, ra at 1, tp at 4, s0-s11 at
    /// 8, 9 and 18..27.
    void riscv64_syscall_return(syscall_return& image, u64* frame, i64 result) {
        if (frame == nullptr)
            return;

        if (image.mode() == return_mode::ordinary) {
            frame[10] = static_cast<u64>(result);
            frame[32] = image.raw_.sepc;
            // execve rewrites the whole resume point and thread pointer; for
            // a normal syscall these are the values captured at entry, so
            // this is a no-op.
            frame[2]  = image.raw_.sp;
            frame[4]  = image.raw_.tp;
            frame[33] = image.raw_.sstatus;

            return;
        }

        constexpr u32 callee_slots[12] = {8, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
        constexpr u32 temp_slots[7]    = {5, 6, 7, 28, 29, 30, 31};

        frame[1] = image.raw_.ra;
        frame[2] = image.raw_.sp;
        frame[3] = image.raw_.gp;
        frame[4] = image.raw_.tp;

        for (usz index = 0; index < 6; ++index) {
            frame[10 + index] = image.raw_.a[index];
        }

        for (usz index = 0; index < 12; ++index) {
            frame[callee_slots[index]] = image.raw_.callee[index];
        }

        for (usz index = 0; index < 7; ++index) {
            frame[temp_slots[index]] = image.raw_.t[index];
        }

        for (usz index = 0; index < user_fp_register_count; ++index) {
            frame[36 + index] = image.f_[index];
        }

        frame[68] = image.fcsr_ & 0xff;

        frame[32] = image.raw_.sepc;
        frame[33] = image.raw_.sstatus;
    }

    user_context caller_image(const syscall_return& image, u64 rdi, u64 rsi, u64 rdx,
                              u64 r10, u64 r8, u64 r9, u64 fs_base) {
        (void) rdi;
        (void) rsi;
        (void) rdx;
        (void) r10;
        (void) r8;
        (void) r9;

        user_context result;
        user_image   packed{};

        packed.mode = image.raw_.mode;

        for (usz index = 0; index < 6; ++index) {
            packed.a[index] = image.raw_.a[index];
        }

        packed.sepc    = image.raw_.sepc;
        packed.sstatus = image.raw_.sstatus;
        packed.sp      = image.raw_.sp;

        for (usz index = 0; index < 12; ++index) {
            packed.callee[index] = image.raw_.callee[index];
        }

        packed.ra = image.raw_.ra;
        packed.tp = user_thread_pointer(fs_base);
        packed.gp = image.raw_.gp;

        for (usz index = 0; index < user_fp_register_count; ++index) {
            packed.f[index] = image.f_[index];
        }

        packed.fcsr = image.fcsr_;

        for (usz index = 0; index < sizeof(user_image); ++index) {
            static_cast<u8*>(result.data())[index] =
                reinterpret_cast<const u8*>(&packed)[index];
        }

        return result;
    }
} // namespace astia::arch

// Weak fallback: the generic boot layer may provide its own retirement path.
extern "C" __attribute__((weak)) void astia_riscv64_context_returned() {
    while (true) {
        // The host build compiles this file for testing but cannot assemble
        // wfi.
#ifndef ASTIA_HOST_TEST
        __asm__ volatile("wfi");
#endif
    }
}
