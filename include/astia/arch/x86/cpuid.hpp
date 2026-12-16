#pragma once

#include <astia/common.hpp>

// CPUID, shared by every x86 port.  Every feature probe in the tree was
// open-coding the same four-register asm block; this is the one place it
// lives now.

namespace astia::arch::x86 {
    struct cpuid_result {
        u32 eax = 0;
        u32 ebx = 0;
        u32 ecx = 0;
        u32 edx = 0;
    };

    /// Execute CPUID for `leaf`/`subleaf`.  Never called on a CPU that does
    /// not implement CPUID - every x86 we boot on does.
    inline cpuid_result cpuid(u32 leaf, u32 subleaf = 0) {
        cpuid_result result{leaf, 0, subleaf, 0};

        asm volatile("cpuid"
                     : "+a"(result.eax), "=b"(result.ebx), "+c"(result.ecx),
                       "=d"(result.edx));

        return result;
    }

    /// Highest basic CPUID leaf this CPU implements.
    inline u32 cpuid_max_leaf() {
        return cpuid(0).eax;
    }
} // namespace astia::arch::x86
