#pragma once

#include <astia/boot.hpp>
#include <astia/init.hpp>
#include <astia/mm/memory_map.hpp>

namespace astia::mm {
    /// Fill `reserved` from scratch with every boot-owned physical range:
    /// the memory_type::reserved entries of `info.memory` first, then the
    /// loader-owned framebuffer, boot data, initrd and module extents that
    /// are not already covered.  False when the fixed-capacity map cannot
    /// hold them all; the caller must then refuse to boot.
    bool boot_reservations(const boot::boot_info& info, memory_map& reserved);

    core::task<void> step_frames(init::context& ctx);
} // namespace astia::mm
