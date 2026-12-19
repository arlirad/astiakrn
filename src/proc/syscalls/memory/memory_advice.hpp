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

    /// Page-rounded range named by the mlock family.  Linux rounds the start
    /// down and the length up, counting the offset inside the first page
    /// (`PAGE_ALIGN(len + (addr & ~PAGE_MASK))`), so an unaligned address or a
    /// zero length still names the containing page while a zero length at a
    /// page boundary names nothing.  `first`/`last` are page-aligned and
    /// half-open.  False for a negative length or a range that wraps.
    constexpr bool mlock_range(u64 addr, i64 len, u64& first, u64& last) {
        if (len < 0)
            return false;

        constexpr u64 page   = mm::page_size;
        const u64     offset = addr % page;
        const u64     bytes  = static_cast<u64>(len);

        if (bytes > ~u64{0} - offset)
            return false;

        const u64 span = bytes + offset;

        if (span > ~u64{0} - (page - 1))
            return false;

        const u64 rounded = (span + page - 1) & ~(page - 1);

        first = addr & ~(page - 1);

        if (rounded > ~u64{0} - first)
            return false;

        last = first + rounded;

        return true;
    }

    /// Page-rounded range named by madvise.  Linux requires the start to be
    /// page-aligned and rounds the length up; a zero length is a no-op success
    /// that names nothing (it is checked before the mapping is consulted).
    /// False for an unaligned start, a negative length or a wrapping range.
    constexpr bool madvise_range(u64 addr, i64 len, u64& first, u64& last) {
        if (len < 0 || (addr % mm::page_size) != 0)
            return false;

        constexpr u64 page  = mm::page_size;
        const u64     bytes = static_cast<u64>(len);

        first = addr;

        if (bytes == 0) {
            last = addr;

            return true;
        }

        if (bytes > ~u64{0} - (page - 1))
            return false;

        const u64 rounded = (bytes + page - 1) & ~(page - 1);

        if (rounded > ~u64{0} - addr)
            return false;

        last = addr + rounded;

        return true;
    }

    /// Length of the page-rounded span in the i64 form user_memory_range()
    /// takes.  The rounding above is u64 arithmetic and can name a span
    /// above INT64_MAX; such a span cannot be a user range (the user half
    /// ends below 2^63), and casting it would wrap to a negative length, so
    /// reject it explicitly instead.
    constexpr bool advice_span_length(u64 first, u64 last, i64& length) {
        const u64 span = last - first;

        if (span > static_cast<u64>(INT64_MAX))
            return false;

        length = static_cast<i64>(span);

        return true;
    }

    /// Advice madvise() accepts.  All of them are honoured as no-ops and
    /// MADV_DONTNEED in particular cannot discard anything here.  Linux
    /// discards the pages and repopulates them on the next touch (zero-fill
    /// for private anonymous memory, re-read for file-backed mappings).
    /// Ordinary mappings here are eagerly backed, and the fault path has no
    /// read repopulation for them: cow_fault() only repairs write faults on
    /// private writable mappings (the demand-zero path serves lazy stack and
    /// anonymous pages, not discarded data), so unmapping a page would fault
    /// fatally on its next read.  Keeping the contents is a permitted outcome
    /// of an advisory call (POSIX), so the advice is accepted and ignored.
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
