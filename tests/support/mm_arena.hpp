#pragma once

#include <astia/common.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>

#include "arena.hpp"

// mm::phys_region and its holders take frames from the kernel frame allocator
// and objects from mm::heap.  Host tests point both at the shared arena window
// so they exercise the shipping allocators, and report the free-frame count so
// a caller can assert full reclamation.
namespace astia_test {
    using astia::operator""_kib;

    // The heap's arch hook is a no-op on the host: the window is already
    // reachable memory.
    inline bool mm_arena_map(astia::u64, astia::u64) {
        return true;
    }

    inline astia::usz init_mm_world() {
        map_arena();

        static bool ready = false;
        if (!ready) {
            astia::mm::memory_map map;

            map.add(arena_base, arena_size, astia::mm::memory_type::usable);
            astia::mm::kernel_frames().init(map);

            static astia::u8 heap_region[64_kib];

            astia::mm::heap::configure(heap_region, sizeof(heap_region), mm_arena_map);
            astia::mm::heap::init();

            ready = true;
        }

        return astia::mm::kernel_frames().available_frames();
    }
} // namespace astia_test
