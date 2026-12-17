#include <astia/resource_limits.hpp>

#include "../include/arch/riscv32/astia/arch/user_layout.hpp"
#include "../src/plat/riscv32-virt/board.hpp"
#include "support/test.hpp"

// Pin the riscv32 user windows.  On `virt` the device MMIO block sits inside
// the user half of Sv32, so a window placed over it (the TLS arena used to be
// at 0x10000000, the UART and the top of the PLIC window) is silently
// corrupted at runtime.  These checks are the static guard for that class:
// exact values first, then ordering/disjointness and clearance from MMIO.
namespace {
    using namespace astia;

    using policy = arch::riscv32::user_layout_policy;

    constexpr u64 mib = 0x100000;

    // Mirrors include/astia/proc/user_layout.hpp.  That header is not
    // includable here: it binds the *host* arch policy, and two arch policies
    // cannot coexist in one translation unit.
    constexpr u64 tls_reserve = 64 * 1024; // user_dso_tls_reserve
    constexpr u64 stack_bytes = 8 * mib;   // user_stack_bytes

    constexpr u64 max_of(u64 a, u64 b) {
        return a > b ? a : b;
    }

    /// Slot count drives how far the per-thread TLS arena reaches down, and
    /// how wide the AIO ring window is.
    constexpr u64 tls_slots  = resource_limits::policy::threads_per_process;
    constexpr u64 ring_slots = resource_limits::abi::aio_ring_slots;

    /// Main-thread stack window.
    constexpr u64 stack_base = policy::stack_top - stack_bytes;

    /// Lowest slot the arena can hand out before falling back below.
    constexpr u64 tls_arena_base =
        policy::process_tls_first - tls_slots * policy::process_tls_stride;

    /// Conservative top of one TLS image (payload plus the DSO reserve).
    constexpr u64 tls_arena_top = policy::process_tls_first + tls_reserve;

    /// Static TLS payload laid out downwards from `tls_base`.
    constexpr u64 tls_payload_base = policy::tls_base - tls_reserve;

    /// Dynamic-image allocator range (see src/dl/dl.cpp).
    constexpr u64 image_window_base = policy::mmap_top;
    constexpr u64 image_window_top  = policy::tls_base;

    constexpr u64 ring_window_top =
        policy::ring_base + ring_slots * policy::ring_slot_span;

    /// QEMU virt virtio-mmio bank, above the UART (board.hpp has the rest).
    constexpr u64 virtio_mmio_base   = 0x10001000;
    constexpr u64 virtio_mmio_window = 0x8000;

    /// Everything the kernel maps as devices on `virt`.
    constexpr u64 device_window_top =
        max_of(virtio_mmio_base + virtio_mmio_window,
               plat::riscv32_virt::uart_base + plat::riscv32_virt::uart_size);

    ASTIA_TEST(riscv32_user_layout_matches_the_pinned_windows) {
        ASTIA_CHECK(policy::virtual_address_bits == 32);
        ASTIA_CHECK(policy::image_base == 0x00400000);
        ASTIA_CHECK(policy::address_limit == 0x80000000);
        ASTIA_CHECK(policy::stack_top == 0x30000000);
        ASTIA_CHECK(policy::process_tls_first == 0x42000000);
        ASTIA_CHECK(policy::process_tls_stride == mib);
        ASTIA_CHECK(policy::mmap_top == 0x50000000);
        ASTIA_CHECK(policy::tls_base == 0x58000000);
        ASTIA_CHECK(policy::ring_base == 0x60000000);
        ASTIA_CHECK(policy::ring_slot_span == 0x10000);
    }

    ASTIA_TEST(riscv32_user_layout_windows_are_ordered_and_disjoint) {
        // image < stack
        ASTIA_CHECK(policy::image_base < stack_base);

        // stack < TLS arena < mmap_top: the arena allocates downwards, so its
        // lowest slot must stay above the stack and its top below the mmap
        // ceiling and the dynamic-image range.
        ASTIA_CHECK(policy::stack_top <= tls_arena_base);
        ASTIA_CHECK(tls_arena_top <= policy::mmap_top);
        ASTIA_CHECK(policy::mmap_top < policy::tls_base);

        // TLS payload < ring < address_limit, with room below the kernel.
        ASTIA_CHECK(tls_payload_base >= policy::mmap_top);
        ASTIA_CHECK(policy::tls_base + tls_reserve <= policy::ring_base);
        ASTIA_CHECK(ring_window_top <= policy::address_limit);
        ASTIA_CHECK(policy::ring_base % policy::ring_slot_span == 0);

        // The dynamic-image range is non-empty and clear of the ring.
        ASTIA_CHECK(image_window_base < image_window_top);
        ASTIA_CHECK(image_window_top <= policy::ring_base);

        // The arena's span below `process_tls_first` must not reach the
        // UART/PLIC block even at the lowest slot.
        ASTIA_CHECK(tls_arena_base > device_window_top);
    }

    ASTIA_TEST(riscv32_user_layout_stays_clear_of_virt_mmio) {
        ASTIA_CHECK(stack_base > device_window_top);
        ASTIA_CHECK(tls_arena_base > device_window_top);
        ASTIA_CHECK(tls_payload_base > device_window_top);
        ASTIA_CHECK(policy::ring_base > device_window_top);

        // Each named device bank ends below every user window.
        ASTIA_CHECK(stack_base >=
                    plat::riscv32_virt::plic_base + plat::riscv32_virt::plic_size);
        ASTIA_CHECK(stack_base >=
                    plat::riscv32_virt::uart_base + plat::riscv32_virt::uart_size);
        ASTIA_CHECK(stack_base >= plat::riscv32_virt::clint_base + 0x10000);
    }

    ASTIA_TEST(riscv32_user_layout_canonical_addresses) {
        ASTIA_CHECK(policy::is_canonical(0));
        ASTIA_CHECK(policy::is_canonical(policy::address_limit - 1));
        ASTIA_CHECK(policy::is_canonical(0xffffffff));
        ASTIA_CHECK(!policy::is_canonical(0x100000000));
    }
} // namespace
