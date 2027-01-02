#pragma once

#include <astia/arch/user_layout.hpp>
#include <astia/arch/user_layout_policy.hpp>
#include <astia/common.hpp>
#include <astia/proc/user_layout_constants.hpp>
#include <astia/resource_limits.hpp>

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
    /// A port whose user window is small caps the stack below the usual
    /// 8 MiB with `stack_limit_bytes`.
    template <typename Policy>
    constexpr u64 stack_limit_of() {
        if constexpr (requires { Policy::stack_limit_bytes; })
            return static_cast<u64>(Policy::stack_limit_bytes);
        else
            return user_stack_limit(Policy::stack_top);
    }

    inline constexpr u64 user_stack_bytes = stack_limit_of<user_layout_policy>();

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

    inline constexpr u64 user_tls_payload_max_pages =
        (process_tls_stride - user_dso_tls_reserve) / mm::page_size;
    inline constexpr u64 user_tls_mapping_max =
        user_dso_tls_reserve + user_tls_payload_max_pages * mm::page_size;
    inline constexpr u64 user_tls_initial_base = user_tls_base - user_dso_tls_reserve;
    inline constexpr u64 user_tls_initial_top =
        user_tls_initial_base <= ~u64{0} - user_tls_mapping_max
            ? user_tls_initial_base + user_tls_mapping_max
            : 0;
    inline constexpr u64 user_dl_top = user_tls_initial_base;

    template <typename Policy>
    concept policy_has_tls_arena_lower_bound =
        requires { Policy::tls_arena_lower_bound; };

    template <typename Policy>
    constexpr u64 tls_arena_lower_bound_of() {
        if constexpr (policy_has_tls_arena_lower_bound<Policy>)
            return static_cast<u64>(Policy::tls_arena_lower_bound);
        else
            return user_image_base;
    }

    constexpr u64 user_tls_arena_lower_bound =
        tls_arena_lower_bound_of<user_layout_policy>();
    constexpr u64 user_tls_slot_capacity =
        process_tls_first > user_tls_arena_lower_bound&& user_tls_mapping_max != 0
            ? (process_tls_first - user_tls_arena_lower_bound) / user_tls_mapping_max
            : 0;
    constexpr u64 user_tls_arena_floor =
        process_tls_first - user_tls_slot_capacity * user_tls_mapping_max;
    constexpr u64 user_tls_arena_top = process_tls_first <= ~u64{0} - user_tls_mapping_max
                                           ? process_tls_first + user_tls_mapping_max
                                           : 0;

    constexpr bool tls_slot_range(u32 slot, u64 mapping_bytes, u64& base) {
        if (mapping_bytes == 0 || mapping_bytes > user_tls_mapping_max ||
            static_cast<u64>(slot) >= user_tls_slot_capacity ||
            static_cast<u64>(slot) > process_tls_first / mapping_bytes)
            return false;

        const u64 offset = static_cast<u64>(slot) * mapping_bytes;

        base = process_tls_first - offset;

        return base >= user_tls_arena_floor && base <= process_tls_first &&
               mapping_bytes <= user_address_limit - base &&
               mapping_bytes <= user_tls_arena_top - base;
    }

    constexpr bool user_range_overlaps(u64 base, u64 bytes, u64 first, u64 last) {
        return bytes != 0 && base < last && first < base + bytes && base + bytes >= base;
    }

    constexpr bool user_range_overlaps_reserved(u64 base, u64 bytes) {
        if (bytes == 0 || base > user_address_limit || bytes > user_address_limit - base)
            return true;

        const u64 ring_last =
            user_ring_base +
            static_cast<u64>(resource_limits::abi::aio_ring_slots) * user_ring_slot_span;

        if (user_range_overlaps(base, bytes, user_ring_base, ring_last) ||
            user_range_overlaps(base, bytes, user_tls_arena_floor, user_tls_arena_top) ||
            user_range_overlaps(base, bytes, user_tls_initial_base, user_tls_initial_top))
            return true;

#if defined(__arm__)
#if defined(ASTIA_ARMV7_SUN4I)
        if (user_range_overlaps(base, bytes, 0x01c00000ull, 0x02000000ull) ||
            user_range_overlaps(base, bytes, 0x40000000ull, 0x82000000ull))
            return true;
#else
        if (user_range_overlaps(base, bytes, 0x08000000ull, 0x10000000ull) ||
            user_range_overlaps(base, bytes, user_layout_policy::shared_pcie_base,
                                user_layout_policy::shared_pcie_end) ||
            user_range_overlaps(base, bytes, user_layout_policy::shared_ram_base,
                                user_layout_policy::shared_ram_end))
            return true;
#endif
#elif defined(__riscv) && __riscv_xlen == 32
        if (user_range_overlaps(base, bytes, 0x0c000000ull, 0x12000000ull) ||
            user_range_overlaps(base, bytes, 0x10000000ull, 0x10000100ull))
            return true;
#endif

        return false;
    }

    constexpr bool user_range_overlaps_executable_reserved(u64 base, u64 bytes) {
        if (user_range_overlaps_reserved(base, bytes))
            return true;

#if defined(__arm__) && !defined(ASTIA_ARMV7_SUN4I)
        return user_range_overlaps(base, bytes, user_layout_policy::shared_pcie_base,
                                   user_layout_policy::shared_ram_end);
#endif

        return false;
    }

    static_assert(user_tls_base - user_dso_tls_reserve >=
                  user_layout_policy::process_tls_first);
    static_assert(process_tls_stride >= user_tls_mapping_max &&
                  process_tls_stride % mm::page_size == 0);
    static_assert(user_tls_arena_floor >= user_tls_arena_lower_bound);
    static_assert(user_tls_arena_top > process_tls_first &&
                  user_tls_arena_top <= user_address_limit);
    static_assert(user_tls_initial_base < user_tls_initial_top &&
                  user_tls_initial_top <= user_address_limit);
    static_assert(user_tls_arena_floor >= user_stack_top ||
                  user_tls_arena_top <= user_stack_top - user_stack_bytes);
    static_assert(user_tls_initial_base >= user_layout_policy::process_tls_first);
    static_assert(user_mmap_top < user_dl_top);
    static_assert(user_dl_top <= user_tls_initial_base);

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
