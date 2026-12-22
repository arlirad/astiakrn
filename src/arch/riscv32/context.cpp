#include "context.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/tls.hpp>
#include <astia/mm/heap.hpp>

#include "../../core/panic.hpp"

extern "C" void astia_riscv32_context_bootstrap();
extern "C" void astia_riscv32_context_returned();
extern "C" void astia_riscv32_user_start();
extern "C" void astia_riscv32_user_fork_bootstrap();

namespace astia::arch {
    namespace {
        constexpr u32 context_pool_size = 8;

        context context_pool[context_pool_size]{};
        bool    context_used[context_pool_size]{};

        // RISC-V TLS is variant I with tp one past the TCB: the loader keeps
        // the TCB start as the process TLS base and lays the static image out
        // at base + lead.  Program the architectural thread pointer (the
        // image start) rather than the TCB start, or the TCB self word
        // aliases the first TLS variable (libc's g_ring at tp+0).
        //
        // Contract with exec: exec publishes user_tls_base + lead + delta,
        // and the weak default delta is -lead, so tp_out is the TCB BASE.
        // The TLS image (first PT_TLS byte) starts at tp_out + lead - the
        // architectural TP this entry programs.  Net: TP = user_tls_base +
        // lead (16).  _tls_tcb stays the TCB base for clone.
        u32 user_thread_pointer(u64 tls_base) {
            if (tls_base == 0)
                return 0;

            return static_cast<u32>(tls_base + tls_thread_pointer_offset());
        }
    } // namespace

    context* context_create() {
        // The static pool serves early boot, before the heap exists.  Runtime
        // threads (services, forks) come from the heap: a fixed pool of eight
        // runs out as soon as a few processes are alive and makes fork fail
        // with EAGAIN (same shape as armv7's astiakrn#768).
#if defined(ASTIA_RISCV32_GENERIC)
        if (mm::heap::ready()) {
            if (context* value = new context{})
                return value;
        }
#endif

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

#if defined(ASTIA_RISCV32_GENERIC)
        delete value;
#endif
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        if (value == nullptr || stack_top == 0 || entry == 0)
            return false;

        *value    = context{};
        value->sp = static_cast<u32>(stack_top);
        value->ra =
            static_cast<u32>(reinterpret_cast<usz>(&astia_riscv32_context_bootstrap));
        value->s0 = static_cast<u32>(entry);

        return true;
    }

    // The user-mode entry path drops to U-mode from the thread's kernel
    // stack: sret restores sepc and the user sp prepared here.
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
        value->sp = static_cast<u32>(kernel_stack_top);
        value->ra = static_cast<u32>(reinterpret_cast<usz>(&astia_riscv32_user_start));
        value->s0 = static_cast<u32>(entry);
        value->s1 = static_cast<u32>(user_stack_top);
        value->s2 = static_cast<u32>(argument0);
        value->s3 = static_cast<u32>(argument1);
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

        *reinterpret_cast<user_image*>(image_base) =
            *reinterpret_cast<const user_image*>(image->data());

        *value    = context{};
        value->sp = static_cast<u32>(kernel_stack_top);
        value->ra =
            static_cast<u32>(reinterpret_cast<usz>(&astia_riscv32_user_fork_bootstrap));
        value->s0 = static_cast<u32>(image_base);

        return true;
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->tp = user_thread_pointer(fs_base);

        // tp is part of the switched context, so this value is installed by
        // the next context_switch.  execve resumes its own frame without
        // switching, which is why context_activate_fs_base() also updates
        // the return image the frame is restored from.
    }

    void context_activate_fs_base(const context* value, syscall_return& image) {
        if (value == nullptr)
            return;

        // The syscall return path restores x4 from the trap frame, so the new
        // thread pointer must travel through the image it applies.
        image.set_thread_pointer(value->tp);
    }

    u32 context_saved_trap_depth(const context* value) {
        return value == nullptr ? 0 : value->trap_depth;
    }

    u64 user_resume_flags() {
        // sret to U-mode (SPP=0) with interrupts open (SPIE=1).
        return u64{1} << 5;
    }

    usz user_context_bytes() {
        return sizeof(user_image);
    }

    u64 user_context::stack_pointer() const noexcept {
        return reinterpret_cast<const user_image*>(storage_)->sp;
    }

    user_context caller_image(const syscall_return& image, u64 rdi, u64 rsi, u64 rdx,
                              u64 r10, u64 r8, u64 r9, u64 fs_base) {
        // The six argument registers already travel in the image; the caller's
        // a0 is replaced by 0 in the child by the fork bootstrap.
        (void) rdi;
        (void) rsi;
        (void) rdx;
        (void) r10;
        (void) r8;
        (void) r9;
        // The architectural TP is already in the captured image; the
        // loader's TLS base is not needed here.
        (void) fs_base;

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
        // The captured architectural TP is the exact resumed value; the
        // loader's TLS base is only an input to it.
        packed.tp = image.raw_.tp;
        packed.gp = image.raw_.gp;

        for (usz index = 0; index < sizeof(user_image); ++index) {
            static_cast<u8*>(result.data())[index] =
                reinterpret_cast<const u8*>(&packed)[index];
        }

        return result;
    }

    /// Apply a syscall return image to the Sv32 trap frame: sepc at slot 32,
    /// sstatus at 33, a0-a5 at 10..15, sp at 2, ra at 1, tp at 4, s0-s11 at
    /// 8, 9 and 18..27.
    void riscv32_syscall_return(syscall_return& image, u32* frame, i64 result) {
        if (frame == nullptr)
            return;

        if (image.mode() == return_mode::ordinary) {
            frame[10] = static_cast<u32>(result);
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
        frame[4] = image.raw_.tp;

        for (usz index = 0; index < 8; ++index) {
            frame[10 + index] = image.raw_.a[index];
        }

        for (usz index = 0; index < 12; ++index) {
            frame[callee_slots[index]] = image.raw_.callee[index];
        }

        for (usz index = 0; index < 7; ++index) {
            frame[temp_slots[index]] = image.raw_.t[index];
        }

        frame[3]  = image.raw_.gp;
        frame[32] = image.raw_.sepc;
        frame[33] = image.raw_.sstatus;
    }

    void riscv32_syscall_capture(syscall_return& image, const u32* frame) {
        if (frame == nullptr)
            return;

        constexpr u32 callee_slots[12] = {8, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
        constexpr u32 temp_slots[7]    = {5, 6, 7, 28, 29, 30, 31};

        image.raw_.mode = static_cast<u32>(return_mode::ordinary);

        for (usz index = 0; index < 8; ++index) {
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
    }
} // namespace astia::arch

// Weak fallback: the generic boot layer may provide its own retirement path.
// The host build compiles this file for testing but cannot assemble wfi.
#ifndef ASTIA_HOST_TEST
extern "C" __attribute__((weak)) void astia_riscv32_context_returned() {
    while (true) {
        __asm__ volatile("wfi");
    }
}
#endif
