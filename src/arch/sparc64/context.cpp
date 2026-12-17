#include "context.hpp"

#include <astia/arch/context.hpp>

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

    // Ring-3 entry is not implemented on SPARC64 yet: the trap/return path
    // and the user window handling land with the process bring-up.

    bool context_prepare_user(context*, u64, u64, u64, u64) {
        return false;
    }

    bool context_prepare_user_start(context*, u64, u64, u64, u64, u64, u64) {
        return false;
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

    void context_set_fs_base(context*, u64) {
        // SPARC V9 keeps the thread pointer in %g7; there is no FS base.
    }

    u64 user_context::stack_pointer() const noexcept {
        return 0;
    }

    u64 user_resume_flags() {
        return 0;
    }

    user_context caller_image(const syscall_return& image, u64, u64, u64, u64, u64, u64,
                              u64) {
        (void) image;

        return {};
    }
} // namespace astia::arch
