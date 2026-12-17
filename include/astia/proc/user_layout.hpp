#pragma once

#include <astia/arch/user_layout.hpp>
#include <astia/common.hpp>

namespace astia::proc {
    using user_layout_policy = arch::user_layout_policy;

    inline constexpr u32 user_virtual_address_bits =
        user_layout_policy::virtual_address_bits;
    inline constexpr u64 user_image_base    = user_layout_policy::image_base;
    inline constexpr u64 user_address_limit = user_layout_policy::address_limit;
    inline constexpr u64 user_mmap_top      = user_layout_policy::mmap_top;
    inline constexpr u64 user_stack_top     = user_layout_policy::stack_top;
    inline constexpr u64 user_tls_base      = user_layout_policy::tls_base;
    inline constexpr u64 process_tls_first  = user_layout_policy::process_tls_first;
    inline constexpr u64 process_tls_stride = user_layout_policy::process_tls_stride;
    /// Main-thread stack address-space reservation.  Stack mappings are
    /// lazy (phys_region::create_lazy), so untouched pages cost no frames.
    /// The default stays at 256 KiB to keep spawn/frame accounting stable;
    /// programs that need more (compilers, deeply recursive tools) raise it
    /// with setrlimit(RLIMIT_STACK) up to this ceiling.  The ceiling is half
    /// the stack window (capped at 8 MiB) so a port with a small user address
    /// limit, such as the ARMv7 A10 layout, still leaves room above the stack.
    inline constexpr u64 user_stack_bytes = user_layout_policy::stack_top / 2 < 8_mib
                                                ? user_layout_policy::stack_top / 2
                                                : 8_mib;
    inline constexpr u64 user_stack_default_bytes     = 256_kib;
    inline constexpr u64 thread_stack_alignment_bytes = 16;
    inline constexpr u64 thread_stack_alignment_mask  = thread_stack_alignment_bytes - 1;

#if defined(__mips64__)
    // MIPS64 has a dedicated dynamic-loader window in its layout policy.
    inline constexpr u64 user_dynamic_image_first =
        user_layout_policy::dynamic_image_first;
    inline constexpr u64 user_dynamic_image_last = user_layout_policy::dynamic_image_last;
#else
    // Other ports have no dedicated window yet: keep the dl allocator's
    // historical arguments unchanged until their layouts define one.
    inline constexpr u64 user_dynamic_image_first = user_mmap_top;
    inline constexpr u64 user_dynamic_image_last  = user_tls_base;
#endif
    /// Optional per-policy mmap floor (defaults to 0 when a port does not
    /// declare one): the lowest address anonymous mappings may take.
    template <typename Policy>
    concept policy_has_mmap_floor = requires { Policy::mmap_floor; };

    template <typename Policy>
    constexpr u64 mmap_floor_of() {
        if constexpr (policy_has_mmap_floor<Policy>)
            return static_cast<u64>(Policy::mmap_floor);
        else
            return 0;
    }

    inline constexpr u64 user_mmap_floor = mmap_floor_of<user_layout_policy>();

    inline constexpr u64 user_ring_base        = user_layout_policy::ring_base;
    inline constexpr u64 user_ring_slot_span   = user_layout_policy::ring_slot_span;
    inline constexpr u64 user_tls_tcb_headroom = user_layout_policy::tls_tcb_headroom;

    /// Space reserved below the payload's static TLS block for the static TLS
    /// blocks of interpreted shared objects.  The interpreter lays them out
    /// downward from `user_tls_base`; the kernel keeps the span as address
    /// space and materialises only the pages a probe or template copy
    /// touches, so an unused reserve costs no frames.
    inline constexpr u64 user_dso_tls_reserve = 64_kib;

    static_assert(user_tls_base - user_dso_tls_reserve >=
                  user_layout_policy::process_tls_first);

    constexpr bool is_user_address_canonical(u64 address) {
        return user_layout_policy::is_canonical(address);
    }

    constexpr bool is_user_address_range(u64 address, u64 bytes = 1) {
        return bytes != 0 && address < user_address_limit &&
               bytes - 1 <= user_address_limit - 1 - address &&
               is_user_address_canonical(address) &&
               is_user_address_canonical(address + bytes - 1);
    }

    static_assert(user_image_base < user_mmap_top);
    static_assert(user_mmap_top < user_address_limit);
    static_assert(user_stack_top < user_address_limit);
    static_assert(user_stack_bytes != 0 && (user_stack_bytes % mm::page_size) == 0);
    static_assert(user_stack_top >= user_stack_bytes);
    static_assert(user_ring_slot_span != 0 &&
                  (user_ring_base % user_ring_slot_span) == 0);
    static_assert(user_ring_base + user_ring_slot_span <= user_address_limit);
} // namespace astia::proc
