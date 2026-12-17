#include "cache.hpp"

namespace astia::arch::armv7::cache {
    namespace {
        /// L1 data-cache line size in bytes from CTR.DminLine: the field is
        /// log2 of the line size in words, so 4 << field is the byte count.
        [[nodiscard]] u32 data_line_bytes() {
            u32 ctr = 0;

            __asm__ volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(ctr));

            return 4u << ((ctr >> 16) & 0xfu);
        }

        /// DCCMVAC: clean one data-cache line by MVA to the point of
        /// coherency.
        inline void clean_line(u64 address) {
            __asm__ volatile("mcr p15, 0, %0, c7, c10, 1"
                             :
                             : "r"(static_cast<u32>(address))
                             : "memory");
        }

        /// DCCIMVAC: clean and invalidate one data-cache line by MVA.
        inline void clean_invalidate_line(u64 address) {
            __asm__ volatile("mcr p15, 0, %0, c7, c14, 1"
                             :
                             : "r"(static_cast<u32>(address))
                             : "memory");
        }

        inline void synchronize() {
            __asm__ volatile("dsb" : : : "memory");
        }
    } // namespace

    void clean_data(u64 address, usz bytes) {
        if (bytes == 0)
            return;

        const u64 line = data_line_bytes();
        const u64 end  = address + bytes;

        for (u64 at = address & ~(line - 1); at < end; at += line) {
            clean_line(at);
        }

        synchronize();
    }

    void clean_invalidate_data(u64 address, usz bytes) {
        if (bytes == 0)
            return;

        const u64 line = data_line_bytes();
        const u64 end  = address + bytes;

        for (u64 at = address & ~(line - 1); at < end; at += line) {
            clean_invalidate_line(at);
        }

        synchronize();
    }
} // namespace astia::arch::armv7::cache
