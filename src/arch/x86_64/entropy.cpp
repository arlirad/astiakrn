#include <astia/arch/entropy.hpp>

namespace astia::arch {
    namespace {
        struct cpu_random_capabilities {
            bool rdrand;
            bool rdseed;
        };

        cpu_random_capabilities cpu_random() {
            cpu_random_capabilities capabilities{};

            u32 eax = 1;
            u32 ebx = 0;
            u32 ecx = 0;
            u32 edx = 0;

            asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));

            capabilities.rdrand = (ecx & (1u << 30)) != 0;

            eax = 7;
            ebx = 0;
            ecx = 0;
            edx = 0;

            asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));

            capabilities.rdseed = (ebx & (1u << 18)) != 0;

            return capabilities;
        }

        bool rdseed64(u64& value) {
            u8 success = 0;

            asm volatile("rdseed %0; setc %1" : "=r"(value), "=qm"(success));

            return success != 0;
        }

        bool rdrand64(u64& value) {
            u8 success = 0;

            asm volatile("rdrand %0; setc %1" : "=r"(value), "=qm"(success));

            return success != 0;
        }
    } // namespace

    u32 hardware_random(u64* words, u32 capacity) {
        if (words == nullptr || capacity == 0)
            return 0;

        const cpu_random_capabilities capabilities = cpu_random();

        u32 count = 0;

        while (count < capacity) {
            u64  value = 0;
            bool ready = false;

            if (capabilities.rdseed)
                ready = rdseed64(value);

            if (!ready && capabilities.rdrand)
                ready = rdrand64(value);

            if (!ready)
                break;

            words[count++] = value;
        }

        return count;
    }

    u64 cycle_counter() {
        u32 low  = 0;
        u32 high = 0;

        asm volatile("rdtsc" : "=a"(low), "=d"(high));

        return (static_cast<u64>(high) << 32) | low;
    }
} // namespace astia::arch
