#include <astia/arch/ppc64/hypercall.hpp>

namespace astia::arch::ppc64 {
    u64 hypercall(u64 opcode, u64 argument1, u64 argument2, u64 argument3,
                  u64 argument4) {
        register u64 r3 asm("r3") = opcode;
        register u64 r4 asm("r4") = argument1;
        register u64 r5 asm("r5") = argument2;
        register u64 r6 asm("r6") = argument3;
        register u64 r7 asm("r7") = argument4;

        asm volatile("sc 1"
                     : "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                     :
                     : "memory", "cr0", "ctr", "xer", "r0", "r8", "r9", "r10", "r11",
                       "r12");

        return r3;
    }
} // namespace astia::arch::ppc64
