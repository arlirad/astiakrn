#include "hcall.hpp"

#include <astia/arch/ppc64/hypercall.hpp>

namespace astia::plat::pseries {
    u64 put_term_char(u64 termno, const char* data, u64 count) {
        if (count > 16 || (data == nullptr && count != 0))
            return h_parameter;

        if (count == 0)
            return astia::arch::ppc64::hypercall(h_put_term_char, termno, 0, 0, 0);

        u64 first  = 0;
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

        return astia::arch::ppc64::hypercall(h_put_term_char, termno, count, first,
                                             second);
    }
} // namespace astia::plat::pseries
