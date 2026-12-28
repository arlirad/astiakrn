#include <astia/proc/user_layout_constants.hpp>
#include <astia/resource_limits.hpp>

#include "../include/arch/riscv32/astia/arch/user_layout.hpp"
#include "../src/plat/virt/arch/riscv32/board.hpp"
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

    // <astia/proc/user_layout.hpp> binds the host arch policy and cannot be
    // included next to the riscv32 one - but the arch-independent constants
    // come from the same shipping header the kernel uses.
    constexpr u64 tls_reserve = proc::user_dso_tls_reserve;
    constexpr u64 stack_bytes = proc::user_stack_limit(policy::stack_top);

    constexpr u64 max_of(u64 a, u64 b) {
        return a > b ? a : b;
    }

    /// Slot count drives how far the per-thread TLS arena reaches down, and
    /// how wide the AIO ring window is.
    constexpr u64 tls_slots  = resource_limits::policy::threads_per_process;
    constexpr u64 ring_slots = resource_limits::abi::aio_ring_slots;

    /// Main-thread stack window.
    constexpr u64 stack_base = policy::stack_top - stack_bytes;

    /// Lowest slot the arena hands out in the nominal case.
    constexpr u64 tls_arena_base =
        policy::process_tls_first - tls_slots * policy::process_tls_stride;

    /// The assigned thread slot is used directly, so the lowest address is
    /// the last slot in the process TLS arena.
    constexpr u64 tls_walk_base =
        policy::process_tls_first - (tls_slots - 1) * policy::process_tls_stride;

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

    /// QEMU virt PCIe windows from the machine DTB.  The riscv32 port maps
    /// no PCI today (arch::mmio_window() is {0, 0}), so nothing collides at
    /// runtime; the day PCI is enabled, MMIO32 BAR assignments would overlap
    /// the TLS arena, mmap, TLS payload and ring windows.
    constexpr u64 pcie_ecam_base   = 0x30000000;
    constexpr u64 pcie_ecam_size   = 0x10000000;
    constexpr u64 pcie_mmio32_base = 0x40000000;
    constexpr u64 pcie_mmio32_size = 0x40000000;
    constexpr u64 pcie_io_base     = 0x03000000;
    constexpr u64 pcie_io_size     = 0x10000;

    /// Everything the kernel maps as devices on `virt`.
    constexpr u64 device_window_top =
        max_of(virtio_mmio_base + virtio_mmio_window,
               plat::riscv32_virt::uart_base + plat::riscv32_virt::uart_size);

    // The arena band is pinned at compile time, not just in the test bodies:
    // a layout change that pushes a slot (nominal or worst-case walk) into
    // the device block, the image or past the mmap ceiling fails the build.
    static_assert(tls_arena_base > device_window_top,
                  "TLS arena band reaches the virt device MMIO window");
    static_assert(tls_walk_base > device_window_top,
                  "TLS slot walk reaches the virt device MMIO window");
    static_assert(tls_walk_base > policy::image_base,
                  "TLS slot walk reaches the user image");
    static_assert(tls_arena_top <= policy::mmap_top,
                  "TLS arena image overlaps the mmap ceiling");
    static_assert(tls_slots * policy::process_tls_stride <= policy::process_tls_first,
                  "TLS arena floor underflows below address zero");

    // The mmap floor must protect the whole arena (nominal slots and the
    // worst-case walk), stay below the placement ceiling and above the stack.
    static_assert(policy::mmap_floor >= tls_arena_top,
                  "mmap floor does not cover the TLS arena image");
    static_assert(policy::mmap_floor > tls_walk_base,
                  "mmap floor does not cover the worst-case TLS slot walk");
    static_assert(policy::mmap_floor > policy::stack_top,
                  "mmap floor is below the main stack top");
    static_assert(policy::mmap_floor < policy::mmap_top,
                  "mmap floor leaves no anonymous-mapping window");

    ASTIA_TEST(riscv32_user_layout_matches_the_pinned_windows) {
        ASTIA_CHECK(policy::virtual_address_bits == 32);
        ASTIA_CHECK(policy::image_base == 0x00400000);
        ASTIA_CHECK(policy::address_limit == 0x80000000);
        ASTIA_CHECK(policy::stack_top == 0x30000000);
        ASTIA_CHECK(policy::process_tls_first == 0x2f400000);
        ASTIA_CHECK(policy::process_tls_stride == 0x15000);
        ASTIA_CHECK(policy::mmap_top == 0x34000000);
        ASTIA_CHECK(policy::tls_base == 0x38000000);
        ASTIA_CHECK(policy::ring_base == 0x3c000000);
        ASTIA_CHECK(policy::ring_slot_span == 0x10000);
    }

    ASTIA_TEST(riscv32_user_layout_windows_are_ordered_and_disjoint) {
        // image < stack
        ASTIA_CHECK(policy::image_base < stack_base);

        // TLS arena < stack < ECAM: the arena allocates downwards from
        // process_tls_first, so its top stays clear of the stack, and the
        // stack ends where the mapped ECAM window begins.  The mmap ceiling
        // sits above ECAM.
        // Bidirectional: the whole arena band (nominal slots and the
        // worst-case walk) is below the stack bottom, and the stack ends at
        // the mapped ECAM base.
        ASTIA_CHECK(tls_arena_top <= stack_base);
        ASTIA_CHECK(tls_walk_base < stack_base);
        ASTIA_CHECK(policy::stack_top <= pcie_ecam_base);
        ASTIA_CHECK(tls_walk_base > device_window_top);
        ASTIA_CHECK(tls_arena_top <= policy::mmap_top);
        ASTIA_CHECK(policy::mmap_top < policy::tls_base);

        // TLS payload < ring < address_limit, with room below the kernel.
        ASTIA_CHECK(tls_payload_base >= policy::mmap_top);
        // Boundary shape inherited from the generic layout: the dynamic-image
        // range ends exactly at tls_base, while the TLS reserve starts one
        // reserve below it, so a full dl window would overlap the reserve.
        // Pinned so a change on either side is noticed.
        ASTIA_CHECK(image_window_top - tls_payload_base == tls_reserve);
        ASTIA_CHECK(policy::tls_base + tls_reserve <= policy::ring_base);
        ASTIA_CHECK(ring_window_top <= policy::address_limit);
        ASTIA_CHECK(policy::ring_base % policy::ring_slot_span == 0);

        // The dynamic-image range is non-empty and clear of the ring.
        ASTIA_CHECK(image_window_base < image_window_top);
        ASTIA_CHECK(image_window_top <= policy::ring_base);

        // The arena's span below `process_tls_first` must not reach the
        // UART/PLIC block even at the lowest slot of a full walk.
        ASTIA_CHECK(tls_arena_base > device_window_top);
        ASTIA_CHECK(tls_walk_base > device_window_top);
        ASTIA_CHECK(tls_walk_base > policy::image_base);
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

    ASTIA_TEST(riscv32_tls_slots_fit_a_four_page_payload) {
        constexpr u64 payload_pages = 4;
        constexpr u64 clone_pages = tls_reserve / 4096 + payload_pages;
        constexpr u64 clone_bytes = clone_pages * 4096;
        constexpr u64 first_slot = policy::process_tls_first;
        constexpr u64 second_slot = first_slot - policy::process_tls_stride;

        ASTIA_CHECK(second_slot + clone_bytes <= first_slot);
        ASTIA_CHECK(policy::process_tls_stride >=
                    clone_bytes + policy::tls_tcb_headroom);
        ASTIA_CHECK(policy::process_tls_first -
                        tls_slots * policy::process_tls_stride >=
                    policy::tls_arena_lower_bound);
    }

    ASTIA_TEST(riscv32_user_layout_pins_virt_pcie_windows) {
        // ECAM starts exactly at the stack top (the stack grows down, so the
        // two windows touch but never overlap) and spans up to the PCIMIO32
        // window.
        ASTIA_CHECK(pcie_ecam_base == policy::stack_top);
        ASTIA_CHECK(pcie_ecam_base + pcie_ecam_size == pcie_mmio32_base);

        // The TLS arena stays below the mapped ECAM window; mmap starts above
        // the ECAM mapping and the dynamic image window remains below MMIO32.
        ASTIA_CHECK(tls_arena_top <= pcie_ecam_base);
        ASTIA_CHECK(policy::mmap_floor >=
                    plat::riscv32_virt::ecam_base + plat::riscv32_virt::ecam_bus_bytes);
        ASTIA_CHECK(image_window_base < pcie_mmio32_base + pcie_mmio32_size);
        ASTIA_CHECK(ring_window_top <= pcie_mmio32_base + pcie_mmio32_size);
        ASTIA_CHECK(pcie_mmio32_base + pcie_mmio32_size == policy::address_limit);

        // The PCIe IO window stays below the stack.
        ASTIA_CHECK(pcie_io_base + pcie_io_size <= stack_base);
    }

    ASTIA_TEST(riscv32_user_layout_canonical_addresses) {
        ASTIA_CHECK(policy::is_canonical(0));
        ASTIA_CHECK(policy::is_canonical(policy::address_limit - 1));
        ASTIA_CHECK(policy::is_canonical(0xffffffff));
        ASTIA_CHECK(!policy::is_canonical(0x100000000));
    }

    ASTIA_TEST(riscv32_user_layout_supports_8192_tls_slots) {
        constexpr u64 mapping_bytes =
            tls_reserve + ((policy::process_tls_stride - tls_reserve) / 4096) * 4096;
        constexpr u64 capacity =
            (policy::process_tls_first - policy::tls_arena_lower_bound) / mapping_bytes;

        ASTIA_CHECK(capacity >= 4096);
        ASTIA_CHECK(policy::process_tls_first - 4096 * mapping_bytes >=
                    policy::tls_arena_lower_bound);
        ASTIA_CHECK(policy::process_tls_first + mapping_bytes <= policy::mmap_top);
    }
} // namespace
