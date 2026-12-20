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

    u64 hypercall_read4(u64 hpte_group, u64 output[8]) {
        constexpr u64 h_read   = 0x0c;
        constexpr u64 h_read_4 = 1ULL << 37;

        register u64 r3 asm("r3") = h_read;
        register u64 r4 asm("r4") = h_read_4;
        register u64 r5 asm("r5") = hpte_group;

        register u64 r6 asm("r6");
        register u64 r7 asm("r7");
        register u64 r8 asm("r8");
        register u64 r9 asm("r9");
        register u64 r10 asm("r10");
        register u64 r11 asm("r11");

        asm volatile("sc 1"
                     : "+r"(r3), "+r"(r4), "+r"(r5), "=r"(r6), "=r"(r7), "=r"(r8),
                       "=r"(r9), "=r"(r10), "=r"(r11)
                     :
                     : "memory", "cr0", "ctr", "xer", "r0", "r12");

        output[0] = r4;
        output[1] = r5;
        output[2] = r6;
        output[3] = r7;
        output[4] = r8;
        output[5] = r9;
        output[6] = r10;
        output[7] = r11;

        return r3;
    }

    u64 hypercall_enter(u64 hpte_group, u64 hpte_v, u64 hpte_r, u64& index) {
        constexpr u64 h_enter = 0x08;

        register u64 r3 asm("r3") = h_enter;
        register u64 r4 asm("r4") = 0; /* flags */
        register u64 r5 asm("r5") = hpte_group;
        register u64 r6 asm("r6") = hpte_v;
        register u64 r7 asm("r7") = hpte_r;

        asm volatile("sc 1"
                     : "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                     :
                     : "memory", "cr0", "ctr", "xer", "r0", "r8", "r9", "r10", "r11",
                       "r12");

        index = r4;

        return r3;
    }
} // namespace astia::arch::ppc64
