#pragma once

#include <astia/arch/user_layout.hpp>
#include <astia/arch/user_layout_policy.hpp>
#include <astia/common.hpp>
#include <astia/proc/user_layout_constants.hpp>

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
    /// lazy (phys_region::create_lazy) and grow through the fault path, but
    /// a port whose kernel can touch them without fault handling
    /// (user_layout_policy::stack_must_be_resident) backs them before the
    /// thread runs (SPARC register-window spills run with traps disabled).
    /// The default stays at 256 KiB to keep spawn/frame
    /// accounting stable; programs that need more (compilers, deeply
    /// recursive tools) raise it with setrlimit(RLIMIT_STACK) up to this
    /// ceiling (see user_layout_constants.hpp).
    inline constexpr u64 user_stack_bytes =
        user_stack_limit(user_layout_policy::stack_top);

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

    /// Optional kernel-only PCI windows (ECAM config space and MMIO).  A port
    /// that declares none reports zero sizes, so nothing is reserved.
    template <typename Policy>
    constexpr u64 pci_ecam_base_of() {
        if constexpr (requires { Policy::pci_ecam_base; })
            return static_cast<u64>(Policy::pci_ecam_base);
        else
            return 0;
    }

    template <typename Policy>
    constexpr u64 pci_ecam_bytes_of() {
        if constexpr (requires { Policy::pci_ecam_bytes; })
            return static_cast<u64>(Policy::pci_ecam_bytes);
        else
            return 0;
    }

    template <typename Policy>
    constexpr u64 pci_mmio_base_of() {
        if constexpr (requires { Policy::pci_mmio_base; })
            return static_cast<u64>(Policy::pci_mmio_base);
        else
            return 0;
    }

    template <typename Policy>
    constexpr u64 pci_mmio_bytes_of() {
        if constexpr (requires { Policy::pci_mmio_bytes; })
            return static_cast<u64>(Policy::pci_mmio_bytes);
        else
            return 0;
    }

    inline constexpr u64 user_pci_ecam_base  = pci_ecam_base_of<user_layout_policy>();
    inline constexpr u64 user_pci_ecam_bytes = pci_ecam_bytes_of<user_layout_policy>();
    inline constexpr u64 user_pci_mmio_base  = pci_mmio_base_of<user_layout_policy>();
    inline constexpr u64 user_pci_mmio_bytes = pci_mmio_bytes_of<user_layout_policy>();

    inline constexpr u64 user_ring_base        = user_layout_policy::ring_base;
    inline constexpr u64 user_ring_slot_span   = user_layout_policy::ring_slot_span;
    inline constexpr u64 user_tls_tcb_headroom = user_layout_policy::tls_tcb_headroom;

    static_assert(user_tls_base - user_dso_tls_reserve >=
                  user_layout_policy::process_tls_first);

    constexpr bool is_user_address_canonical(u64 address) {
        return user_layout_policy::is_canonical(address);
    }

    /// Whether [address, address + bytes) lies inside the user window the
    /// layout policy reserves: [image_base, address_limit).  The lower bound
    /// matters on ports whose kernel lives in the same (unified) address
    /// space - ppc32 keeps its identity window below image_base - so "below
    /// the limit" alone would admit a free kernel-side address as a userspace
    /// hint.  The subtraction form rejects a range that wraps.
    constexpr bool is_user_address_range(u64 address, u64 bytes = 1) {
        return bytes != 0 && address >= user_image_base && address < user_address_limit &&
               bytes - 1 <= user_address_limit - 1 - address &&
               is_user_address_canonical(address) &&
               is_user_address_canonical(address + bytes - 1);
    }

    static_assert(user_image_base < user_mmap_top);
    static_assert(user_mmap_top < user_address_limit);
    static_assert(user_stack_top < user_address_limit);
    static_assert(user_stack_bytes != 0 && (user_stack_bytes % mm::page_size) == 0);
    static_assert(user_stack_top >= user_stack_bytes);
    // The initial stack is mapped MAP_FIXED at [user_stack_top -
    // user_stack_bytes, user_stack_top), and src/dl owns
    // [user_dynamic_image_first, user_dynamic_image_last) without consulting
    // process VMAs: the two windows must not overlap (astiakrn#1297).
    static_assert(user_stack_top <= user_dynamic_image_first ||
                      user_stack_top - user_stack_bytes >= user_dynamic_image_last,
                  "the user stack must not overlap the dynamic-image window");
    static_assert(user_ring_slot_span != 0 &&
                  (user_ring_base % user_ring_slot_span) == 0);
    static_assert(user_ring_base + user_ring_slot_span <= user_address_limit);
} // namespace astia::proc
