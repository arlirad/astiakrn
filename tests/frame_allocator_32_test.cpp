// Minimal ILP32 repro for the buddy frame allocator handing out reserved
// frames.  Built -m32 against the kernel headers and the real allocator.cpp.
//
// The allocator uses identity access to "physical" memory, so the fake
// physical arena is a fixed mmap window: everything the allocator touches
// (its metadata, the frames it hands out) is real, mapped host memory.

#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/memory_map.hpp>

#include <sys/mman.h>

#include <cstdio>

// The allocator reserves [__kernel_start, __kernel_end); these are the host
// binary's own data addresses, outside the fake arena (harmless).
extern "C" char __kernel_start[];
extern "C" char __kernel_end[];

char __kernel_start[4096];
char __kernel_end[1];

int main() {
    using namespace astia;

    constexpr unsigned long long arena_base = 0x40000000ull;
    constexpr unsigned long long arena_size = 0x10000000ull; // 256 MiB

    void* arena =
        mmap(reinterpret_cast<void*>(arena_base), arena_size, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);

    if (arena != reinterpret_cast<void*>(arena_base)) {
        std::printf("SKIP: cannot map the arena\n");

        return 3;
    }

    // One MiB at the arena base stands in for the kernel image; the rest is
    // RAM.  The allocator must never hand out a frame from the first MiB.
    constexpr u64 reserved_size = 0x100000;
    constexpr u64 ram_size      = 0x7f00000;

    mm::memory_map map;

    map.add(arena_base, arena_size, mm::memory_type::usable);

    mm::memory_map reserved;

    reserved.add(arena_base, reserved_size, mm::memory_type::reserved);

    const auto result = mm::kernel_frames().init(map, reserved);

    if (!result.ok()) {
        std::printf("init failed: %d\n", static_cast<int>(result.error));

        return 2;
    }

    std::printf("init ok: usable_end=0x%llx metadata=%llu available=%zu\n",
                static_cast<unsigned long long>(result.usable_end),
                static_cast<unsigned long long>(result.metadata_bytes),
                mm::kernel_frames().available_frames());

    constexpr u64        max_frames = (1ull << 32) / 4096;
    static unsigned char seen[max_frames / 8]{};

    u64 count = 0;

    while (true) {
        const u64 frame = mm::kernel_frames().alloc(1);

        if (frame == mm::allocator::invalid_frame)
            break;

        ++count;

        if (frame >= arena_base && frame < arena_base + reserved_size) {
            std::printf(
                "FAIL: frame 0x%llx inside the reserved MiB after %llu allocations\n",
                static_cast<unsigned long long>(frame),
                static_cast<unsigned long long>(count));

            return 1;
        }

        if (frame < arena_base || frame >= arena_base + arena_size) {
            std::printf(
                "FAIL: frame 0x%llx outside the managed arena after %llu allocations\n",
                static_cast<unsigned long long>(frame),
                static_cast<unsigned long long>(count));

            return 1;
        }

        const u64 index = frame / 4096;

        if ((seen[index / 8] & (1u << (index % 8))) != 0) {
            std::printf("FAIL: frame 0x%llx handed out twice\n",
                        static_cast<unsigned long long>(frame));

            return 1;
        }

        seen[index / 8] |= static_cast<unsigned char>(1u << (index % 8));
    }

    std::printf("PASS: exhausted after %llu frames, none reserved or repeated\n",
                static_cast<unsigned long long>(count));

    return 0;
}
