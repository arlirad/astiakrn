#include "hcall.hpp"

namespace astia::plat::pseries {
    u64 hcall(u64 opcode, u64 argument1, u64 argument2, u64 argument3,
              u64 argument4) {
        register u64 r3 asm("r3") = opcode;
        register u64 r4 asm("r4") = argument1;
        register u64 r5 asm("r5") = argument2;
        register u64 r6 asm("r6") = argument3;
        register u64 r7 asm("r7") = argument4;

        asm volatile("sc 1"
                     : "+r"(r3)
                     : "r"(r4), "r"(r5), "r"(r6), "r"(r7)
                     : "memory", "cr0", "ctr", "xer", "r0", "r8", "r9", "r10",
                       "r11", "r12");

        return r3;
    }

    u64 put_term_char(u64 termno, const char* data, u64 count) {
        if (count > 16 || (data == nullptr && count != 0))
            return h_parameter;

        if (count == 0)
            return hcall(h_put_term_char, termno, 0, 0, 0);

        u64 first = 0;
        u64 second = 0;

        for (u64 index = 0; index < 8 && index < count; ++index) {
            first = (first << 8) | static_cast<u8>(data[index]);
        }

        for (u64 index = 8; index < 16 && index < count; ++index) {
            second = (second << 8) | static_cast<u8>(data[index]);
        }

        // The hypervisor reads the character registers big-endian: byte 0 is
        // the most significant byte of r6 on a big-endian caller.
        first <<= (8 - (count < 8 ? count : 8)) * 8;

        if (count > 8)
            second <<= (8 - (count - 8)) * 8;

        return hcall(h_put_term_char, termno, count, first, second);
    }
} // namespace astia::plat::pseries
