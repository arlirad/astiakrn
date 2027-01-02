// Host module tests load images through their own elf::loader::env, but
// module.cpp still links image_unmap(), which returns frames through
// kernel_frames().release(). These definitions satisfy the link. A test that
// needs a working allocator defines kernel_frames() itself (the weak one here
// yields) or links src/mm/frame/allocator.cpp instead of this file.
#include <astia/mm/frame/allocator.hpp>

#include <cstdio>
#include <cstdlib>

namespace astia::mm {
    [[gnu::weak]] allocator& kernel_frames() {
        static allocator frames;

        return frames;
    }

    void allocator::release(u64 frame, usz count) {
        std::fprintf(stderr, "module_frames_host: unexpected release(0x%llx, %zu)\n",
                     static_cast<unsigned long long>(frame), static_cast<size_t>(count));
        std::abort();
    }
} // namespace astia::mm
