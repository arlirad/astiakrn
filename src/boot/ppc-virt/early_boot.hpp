#pragma once

#include <astia/boot.hpp>
#include <astia/common.hpp>

// Handoff between the ppce500 early entry (early_main.cpp) and the generic
// kernel's init steps.  The early entry parses the DTB, programs TLB1 and
// brings up the console; the init steps then publish the typed boot info and
// set up the heap.
namespace astia::boot::ppc::virt::early {
    /// Heap window inside the identity-mapped RAM.  The early entry splits the
    /// memory map around it so the frame allocator never hands these frames
    /// out twice.  It sits above the addresses QEMU uses for the ppce500
    /// payload assets (the DTB near 46 MiB, `-initrd` at 64 MiB) so a ramdisk
    /// can never be overwritten by heap pages.
    inline constexpr u64 heap_base  = 0x06000000;
    inline constexpr u64 heap_bytes = 0x02000000;

    /// Typed, bootloader-agnostic handoff filled by the early entry.
    const astia::boot::boot_info& info();

    /// True when the heap window lies inside the parsed RAM region.
    bool heap_available();
} // namespace astia::boot::ppc::virt::early
