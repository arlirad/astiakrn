#include "context.hpp"

#include <astia/arch/mips/cp0.hpp>

extern "C" void astia_mips64_context_bootstrap();

// A kernel entry point is not supposed to return.  The bring-up stage has no
// scheduler to retire the context into, so park the CPU.
extern "C" [[noreturn]] void astia_mips64_context_returned() {
    while (true) {
        __asm__ volatile("wait");
    }
}

namespace astia::arch {
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument) {
        *value = context{};

        value->s0     = entry;
        value->s1     = argument;
        value->sp     = stack_top & ~static_cast<u64>(0xf);
        value->ra     = reinterpret_cast<u64>(&astia_mips64_context_bootstrap);
        value->status = 0; // Kernel mode, interrupts masked.

        return true;
    }
} // namespace astia::arch
