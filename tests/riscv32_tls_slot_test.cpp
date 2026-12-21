#include <astia/proc/user_layout_constants.hpp>
#include <astia/resource_limits.hpp>

#include "../include/arch/riscv32/astia/arch/user_layout.hpp"
#include "../src/plat/virt/arch/riscv32/board.hpp"
#include "../src/proc/tls_slot.hpp"
#include "support/test.hpp"

// Threaded-userland TLS validation for the riscv32 `virt` port.  #415 was the
// regression where the per-thread TLS arena sat on the UART at 0x10000000 and
// walked downwards into the PLIC window.  These checks drive the slot
// placement process::clone_tls_for_thread uses and pin every base it can hand
// out against the device MMIO block.
namespace {
    using namespace astia;
    using astia::proc::mmap_region;
    using astia::proc::place_tls_slot;
    using astia::proc::tls_slot_range_free;

    using policy = arch::riscv32::user_layout_policy;

    constexpr u64 mib = 0x100000;

    // <astia/proc/user_layout.hpp> binds the host arch policy and cannot be
    // included next to the riscv32 one - but the arch-independent constants
    // come from the same shipping header the kernel uses.
    constexpr u64 tls_reserve = proc::user_dso_tls_reserve;
    constexpr u64 stack_bytes = proc::user_stack_limit(policy::stack_top);

    constexpr u32 slots  = resource_limits::policy::threads_per_process;
    constexpr u64 first  = policy::process_tls_first;
    constexpr u64 stride = policy::process_tls_stride;

    /// Highest (id 0) and lowest nominal slot bases.
    constexpr u64 nominal_lowest = first - (slots - 1) * stride;

    /// Conservative floor of the walk: `slots - 1` strides to the initial
    /// candidate plus `slots - 1` steps of the search loop.
    constexpr u64 walk_floor = first - (2 * slots - 1) * stride;

    constexpr u64 stack_base = policy::stack_top - stack_bytes;
    constexpr u64 tls_limit  = policy::tls_base - tls_reserve;

    /// The device MMIO block inside the Sv32 user window: CLINT, PLIC, UART
    /// and virtio-mmio all live in [device_base, device_top).
    constexpr u64 device_base = 0x00100000;
    constexpr u64 device_top  = 0x10010000;

    constexpr u64 page_bytes = 4096;

    /// Reserve plus four payload pages: a representative TLS image.  Its
    /// exact size only widens each slot, and every bound keeps most of a
    /// stride of headroom.
    constexpr u64 image_bytes = tls_reserve + 4 * page_bytes;
    constexpr usz image_pages = image_bytes / page_bytes;

    constexpr bool overlaps_device(u64 base, u64 bytes) {
        return base < device_top && device_base < base + bytes;
    }

    /// A process-shaped VMA list: the TLS source image sits at the top of the
    /// DSO reserve, and every allocated slot is filed into the same list
    /// clone_tls_for_thread scans.
    struct world {
        mmap_region  source{};
        mmap_region  nodes[2 * slots]{};
        mmap_region* regions = nullptr;
        u32          used    = 0;

        world() {
            source.base  = tls_limit;
            source.pages = image_pages;
            regions      = &source;
        }

        bool range_free(u64 base, u64 bytes) const {
            return tls_slot_range_free(regions, base, bytes);
        }

        bool place(u32 id, u64& base) {
            if (!place_tls_slot(
                    {first, stride, slots}, id, image_bytes,
                    [this](u64 candidate, u64 bytes) {
                        return range_free(candidate, bytes);
                    },
                    base))
                return false;

            nodes[used].base  = base;
            nodes[used].pages = image_pages;
            nodes[used].next  = regions;
            regions           = &nodes[used];

            ++used;

            return true;
        }
    };
} // namespace

ASTIA_TEST(riscv32_tls_slots_are_distinct_and_clear_of_device_mmio) {
    world w;

    u64 bases[slots]{};

    for (u32 id = 0; id < slots; ++id) {
        u64 base = 0;

        ASTIA_CHECK(w.place(id, base));
        ASTIA_CHECK(base == first - id * stride);
        ASTIA_CHECK(base >= nominal_lowest);
        ASTIA_CHECK(base < tls_limit);
        ASTIA_CHECK(!overlaps_device(base, image_bytes));
        ASTIA_CHECK(base + image_bytes <= tls_limit);

        for (u32 other = 0; other < id; ++other) {
            ASTIA_CHECK(base != bases[other]);
        }

        bases[id] = base;
    }

    ASTIA_CHECK(bases[0] == 0x2f400000);
    ASTIA_CHECK(bases[slots - 1] == 0x2e500000);
    ASTIA_CHECK(nominal_lowest > device_top);
    ASTIA_CHECK(first + image_bytes <= stack_base);
    ASTIA_CHECK(first < policy::mmap_top);
}

ASTIA_TEST(riscv32_tls_slot_walk_floor_stays_between_the_stack_and_mmap) {
    u64 lowest_probe = ~u64{0};
    u32 probes       = 0;

    for (u32 id = 0; id < slots; ++id) {
        u64 base = 0;

        ASTIA_CHECK(!place_tls_slot(
            {first, stride, slots}, id, image_bytes,
            [&](u64 candidate, u64) {
                ++probes;

                if (candidate < lowest_probe)
                    lowest_probe = candidate;

                return false;
            },
            base));
    }

    ASTIA_CHECK(probes == slots * slots);
    ASTIA_CHECK(lowest_probe == first - (2 * slots - 2) * stride);
    ASTIA_CHECK(lowest_probe >= walk_floor);
    ASTIA_CHECK(walk_floor > device_top);
    ASTIA_CHECK(walk_floor < policy::mmap_top);

    // The first candidate of the last slot must never be address zero (the
    // "no room" sentinel): with `first` one stride below the slot-0 offset,
    // id slots-1 starts exactly at 0 and has to be rejected up front.
    u64 base = 0;

    ASTIA_CHECK(!place_tls_slot(
        {(slots - 1) * stride, stride, slots}, slots - 1, image_bytes,
        [](u64, u64) { return true; }, base));

    // The walk must not step onto zero either: first == stride, slot 0 is
    // rejected, and the next candidate would be 0 - which the probe would
    // happily accept.
    ASTIA_CHECK(!place_tls_slot(
        {stride, stride, 2}, 0, image_bytes,
        [](u64 candidate, u64) { return candidate == 0; }, base));

    // The band the walk can touch, [walk_floor, first], sits strictly inside
    // both the stack window below and the mmap ceiling above.
    ASTIA_CHECK(walk_floor == 0x2d500000);
    ASTIA_CHECK(walk_floor > device_top);
    ASTIA_CHECK(walk_floor < first);
    ASTIA_CHECK(first < policy::mmap_top);
    ASTIA_CHECK(first < tls_limit);
}

ASTIA_TEST(riscv32_tls_slots_never_reuse_an_occupied_slot) {
    world w;

    for (u32 id = 0; id < slots; ++id) {
        u64 base = 0;

        ASTIA_CHECK(w.place(id, base));
        ASTIA_CHECK(base == first - id * stride);
    }

    u64 base = 0;

    // The whole table below the top slot is occupied: the search is bounded
    // to the table and fails rather than reusing a live slot.
    ASTIA_CHECK(!w.place(0, base));
    ASTIA_CHECK(!w.place(slots, base));

    // An id that starts at the bottom of the table still finds the first free
    // stride below it.
    ASTIA_CHECK(w.place(slots - 1, base));
    ASTIA_CHECK(base == first - slots * stride);
    ASTIA_CHECK(base > device_top);
}

ASTIA_TEST(riscv32_tls_device_window_covers_the_virt_mmio) {
    using namespace plat::riscv32_virt;

    constexpr u64 virtio_base = 0x10001000;
    constexpr u64 virtio_size = 0x8000;

    ASTIA_CHECK(device_base <= clint_base);
    ASTIA_CHECK(clint_base + 0x10000 <= device_top);
    ASTIA_CHECK(device_base <= plic_base);
    ASTIA_CHECK(plic_base + plic_size <= device_top);
    ASTIA_CHECK(device_base <= uart_base);
    ASTIA_CHECK(uart_base + uart_size <= device_top);
    ASTIA_CHECK(device_base <= virtio_base);
    ASTIA_CHECK(virtio_base + virtio_size <= device_top);
}
