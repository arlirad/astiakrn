#include "arena.hpp"

#include <sys/mman.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>

namespace astia_test {
    void* map_arena_at(astia::u64 base, astia::u64 size) {
        void* wanted = reinterpret_cast<void*>(base);
        // NOREPLACE rather than MAP_FIXED: never clobber an existing mapping,
        // and fail loudly if the window is unexpectedly occupied.
        void* got = ::mmap(
            wanted, size, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
        if (got != wanted) {
            const int error = errno;

            std::fprintf(stderr,
                         "astia_test: mmap of arena at 0x%llx failed (%p, errno=%d)\n",
                         static_cast<unsigned long long>(base), got, error);
            std::abort();
        }

        return got;
    }

    void* map_arena() {
        static void* mapped = map_arena_at(arena_base, arena_size);

        return mapped;
    }
} // namespace astia_test
