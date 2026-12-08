#include <astia/arch/cpu.hpp>

namespace astia::arch {
    void cpu::relax() noexcept {}

    void cpu::halt() {}

    void cpu::flush_write_combining() noexcept {}

    void cpu::store_fence() noexcept {}

    void cpu::full_fence() noexcept {}
} // namespace astia::arch
