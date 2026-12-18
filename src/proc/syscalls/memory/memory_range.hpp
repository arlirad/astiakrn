#pragma once

#include <astia/common.hpp>
#include <astia/proc/user_layout.hpp>
#include <astia/span.hpp>

#include "../../proc.hpp"
#include "user_mem.hpp"

namespace astia::proc::syscalls {
    /// Shape-check the user range named by mlock/munlock/madvise: non-empty,
    /// non-null, entirely in the caller's user half and non-wrapping.  The
    /// returned span still has to be checked against the caller's page map
    /// (it may name pages that are not mapped); this only decides whether the
    /// call is well formed.
    inline bool user_memory_range(proc::process* owner, u64 addr, i64 len,
                                  span<u8>& out) {
        if (owner == nullptr || len <= 0)
            return false;

        const u64 length = static_cast<u64>(len);

        if (addr == 0 || !is_user_address_range(addr, length))
            return false;

        out = span<u8>::bytes(addr, length);

        return true;
    }
} // namespace astia::proc::syscalls
