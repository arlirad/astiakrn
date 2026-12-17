#include <astia/arch/cpu.hpp>

// The standalone bring-up image links the arch page_map for the kernel-half
// proof, and page_map's spinlock needs cpu::relax().  The generic kernel gets
// it from port.cpp; the bring-up never contends, so a nop suffices.
namespace astia::arch {
    void cpu::relax() noexcept {
        asm volatile("nop");
    }
} // namespace astia::arch
