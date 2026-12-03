#include <astia/arch/platform.hpp>

#include "host_cpu.hpp"

namespace {
    astia::u32 online_count = 1;
}

namespace astia::arch::platform {
    u32 online_cpu_count() {
        return online_count;
    }
} // namespace astia::arch::platform

namespace astia::arch::test {
    void set_online_cpu_count(u32 count) {
        online_count = count == 0 ? 1 : count;
    }
} // namespace astia::arch::test
