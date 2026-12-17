#include "context.hpp"

#include <astia/arch/context.hpp>

extern "C" void astia_riscv32_context_bootstrap();
extern "C" void astia_riscv32_context_returned();
extern "C" void astia_riscv32_user_start();

namespace astia::arch {
    namespace {
        constexpr u32 context_pool_size = 8;

        context context_pool[context_pool_size]{};
        bool    context_used[context_pool_size]{};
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
        value->s4 = static_cast<u32>(fs_base);
        value->tp = static_cast<u32>(fs_base);

        return true;
    }

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        (void) value;
        (void) kernel_stack_top;
        (void) image;

        return false;
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->tp = static_cast<u32>(fs_base);
    }

    u64 user_resume_flags() {
        // sret to U-mode (SPP=0) with interrupts open (SPIE=1).
        return u64{1} << 5;
    }

    usz user_context_bytes() {
        return 0;
    }

    u64 user_context::stack_pointer() const noexcept {
        return 0;
    }

    user_context caller_image(const syscall_return& image, u64 rdi, u64 rsi, u64 rdx,
                              u64 r10, u64 r8, u64 r9, u64 fs_base) {
        (void) image;
        (void) rdi;
        (void) rsi;
        (void) rdx;
        (void) r10;
        (void) r8;
        (void) r9;
        (void) fs_base;

        return {};
    }
} // namespace astia::arch

// Weak fallback: the generic boot layer may provide its own retirement path.
extern "C" __attribute__((weak)) void astia_riscv32_context_returned() {
    while (true) {
        __asm__ volatile("wfi");
    }
}
