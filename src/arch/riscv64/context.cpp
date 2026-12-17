#include "context.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/syscall_image.hpp>

extern "C" void astia_riscv64_context_bootstrap();
extern "C" void astia_riscv64_context_returned();
extern "C" void astia_riscv64_user_start();
extern "C" void astia_riscv64_user_fork_bootstrap();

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
        value->s4 = fs_base;
        value->tp = fs_base;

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
            value->tp = fs_base;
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
        packed.tp = fs_base;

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
        __asm__ volatile("wfi");
    }
}
