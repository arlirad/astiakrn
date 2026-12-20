#pragma once

#include <astia/common.hpp>

// ppc64 user resume image consumed by astia_ppc64_user_bootstrap
// (context.S): every GPR, CR, LR, CTR, XER and the rfid pair.  The
// bootstrap restores the registers by fixed offset, so the field order is
// ABI pinned below.  context_prepare_user_start builds one for a first
// entry; context_prepare_fork stages the parent's for a forked child.
namespace astia::arch::ppc64 {
    struct user_image {
        u64 gpr[32];
        u64 cr;
        u64 lr;
        u64 ctr;
        u64 xer;
        u64 srr0;
        u64 srr1;
        /// Checked by the bootstrap before it trusts the image: a context
        /// whose r14 is not a prepared user image (the crossed r14/LR case)
        /// fails here instead of rfid'ing into a heap address.
        u32 guard;
        u32 reserved;

        static constexpr u32 guard_value = 0x41505036; // "APP6"
    };

    static_assert(sizeof(user_image) == 39 * sizeof(u64));
    static_assert(__builtin_offsetof(user_image, cr) == 8 * 32);
    static_assert(__builtin_offsetof(user_image, lr) == 8 * 33);
    static_assert(__builtin_offsetof(user_image, ctr) == 8 * 34);
    static_assert(__builtin_offsetof(user_image, xer) == 8 * 35);
    static_assert(__builtin_offsetof(user_image, srr0) == 8 * 36);
    static_assert(__builtin_offsetof(user_image, srr1) == 8 * 37);
    static_assert(__builtin_offsetof(user_image, guard) == 8 * 38);
} // namespace astia::arch::ppc64
