#pragma once

#include <astia/api/syscalls.h>
#include <astia/common.hpp>

/*
 * Pure argument validators for the memory-residency calls (mlock family and
 * madvise).  They live apart from the handlers so host tests can exercise
 * them without a process or a page map.
 */

namespace astia::proc::syscalls {
    /// MCL_ONFAULT only qualifies a lock of current or future mappings;
    /// alone it is meaningless, and unknown bits are always invalid.
    constexpr bool valid_mlockall_flags(u32 flags) {
        constexpr u32 known = MCL_CURRENT | MCL_FUTURE | MCL_ONFAULT;

        if ((flags & ~known) != 0)
            return false;

        if ((flags & MCL_ONFAULT) != 0 && (flags & (MCL_CURRENT | MCL_FUTURE)) == 0)
            return false;

        return true;
    }

    /// Advice madvise() accepts.  All of them are honoured as no-ops: with
    /// no swap, pages are never reclaimed behind the process's back, so
    /// keeping their contents is always a permitted outcome of a hint -
    /// including MADV_DONTNEED, whose contract allows the data to survive.
    constexpr bool valid_madvise_advice(u32 advice) {
        switch (advice) {
        case MADV_NORMAL:
        case MADV_RANDOM:
        case MADV_SEQUENTIAL:
        case MADV_WILLNEED:
        case MADV_DONTNEED:
        case MADV_FREE:
        case MADV_DOFORK:
        case MADV_DONTFORK:
        case MADV_DONTDUMP:
        case MADV_DODUMP:
            return true;
        default:
            return false;
        }
    }
} // namespace astia::proc::syscalls
