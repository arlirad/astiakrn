#pragma once

#include <astia/common.hpp>

// Memory-attribute policy shared by the ARMv7 section (MMU bring-up) and
// small-page (page map) descriptors.
//
// Normal memory is Shareable only when more than one CPU can run.  A
// uniprocessor Cortex-A8 has no external coherency monitor, and exclusive
// accesses (LDREX/STREX, used by the slab allocator and every lock-free
// reference count) to Shareable memory can fail permanently there - observed
// on an Allwinner A10 as a synchronous external abort inside an atomic add.
// A multiprocessor, on the other hand, needs Shareable normal memory for cache
// coherency between cores.
//
// The attribute must be identical for every mapping of a physical page for
// the lifetime of those mappings (ARMv7 requirement), so this is a static
// property of the port - not a runtime check of the currently online CPUs.
#if !defined(ASTIA_ARMV7_MAX_CPUS)
#define ASTIA_ARMV7_MAX_CPUS 1
#endif

namespace astia::arch::armv7 {
    /// CPUs this port can run (distinct from gicv2's interrupt-controller
    /// limit).
    inline constexpr u32 port_max_cpus = ASTIA_ARMV7_MAX_CPUS;

    inline constexpr bool shareable_normal_memory = port_max_cpus > 1;
} // namespace astia::arch::armv7
