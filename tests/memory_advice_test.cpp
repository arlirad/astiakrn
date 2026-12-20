#include "../src/proc/syscalls/memory/memory_advice.hpp"
#include "support/test.hpp"

// Argument validation for the memory-residency syscalls: the accepted
// mlockall flag combinations, the madvise advices and the page-rounded ranges
// are pure predicates, so they run on the host without a process or a page
// map.
namespace {
    using namespace astia;

    ASTIA_TEST(mlockall_accepts_current_future_and_onfault_qualifiers) {
        ASTIA_CHECK(proc::syscalls::valid_mlockall_flags(0));
        ASTIA_CHECK(proc::syscalls::valid_mlockall_flags(MCL_CURRENT));
        ASTIA_CHECK(proc::syscalls::valid_mlockall_flags(MCL_FUTURE));
        ASTIA_CHECK(proc::syscalls::valid_mlockall_flags(MCL_CURRENT | MCL_FUTURE));
        ASTIA_CHECK(proc::syscalls::valid_mlockall_flags(MCL_CURRENT | MCL_ONFAULT));
        ASTIA_CHECK(
            proc::syscalls::valid_mlockall_flags(MCL_CURRENT | MCL_FUTURE | MCL_ONFAULT));
    }

    ASTIA_TEST(mlockall_rejects_onfault_alone_and_unknown_bits) {
        ASTIA_CHECK(!proc::syscalls::valid_mlockall_flags(MCL_ONFAULT));
        ASTIA_CHECK(!proc::syscalls::valid_mlockall_flags(0x8));
        ASTIA_CHECK(!proc::syscalls::valid_mlockall_flags(0xffffffffu));
    }

    ASTIA_TEST(madvise_accepts_the_hint_advices) {
        ASTIA_CHECK(proc::syscalls::valid_madvise_advice(MADV_NORMAL));
        ASTIA_CHECK(proc::syscalls::valid_madvise_advice(MADV_DONTNEED));
        ASTIA_CHECK(proc::syscalls::valid_madvise_advice(MADV_DONTDUMP));

        // MADV_DONTNEED stays a hint: without a read-fault repopulation path
        // the pages cannot be discarded, and keeping their contents is a
        // permitted outcome of advisory advice.
    }

    ASTIA_TEST(madvise_rejects_unknown_advice) {
        ASTIA_CHECK(!proc::syscalls::valid_madvise_advice(7));
        ASTIA_CHECK(!proc::syscalls::valid_madvise_advice(0x7fffffffu));
    }

    ASTIA_TEST(madvise_range_requires_an_aligned_start_and_rounds_up) {
        u64 first = 0;
        u64 last  = 0;

        // One byte inside a page still names the whole page.
        ASTIA_CHECK(proc::syscalls::madvise_range(0x1000, 1, first, last));
        ASTIA_CHECK(first == 0x1000 && last == 0x2000);

        ASTIA_CHECK(proc::syscalls::madvise_range(0x2000, 0x1000, first, last));
        ASTIA_CHECK(first == 0x2000 && last == 0x3000);

        // The start, unlike the length, must be page-aligned.
        ASTIA_CHECK(!proc::syscalls::madvise_range(0x1001, 0x1000, first, last));
        ASTIA_CHECK(!proc::syscalls::madvise_range(0x1000, -1, first, last));
    }

    ASTIA_TEST(madvise_zero_length_is_a_noop_success) {
        u64 first = 0;
        u64 last  = 0;

        // Linux returns 0 for an aligned zero-length range without checking
        // that the address is mapped; an unaligned start is still EINVAL.
        ASTIA_CHECK(proc::syscalls::madvise_range(0, 0, first, last));
        ASTIA_CHECK(first == 0 && last == 0);

        ASTIA_CHECK(proc::syscalls::madvise_range(0x4000, 0, first, last));
        ASTIA_CHECK(first == 0x4000 && last == 0x4000);

        ASTIA_CHECK(!proc::syscalls::madvise_range(0x4001, 0, first, last));
    }

    ASTIA_TEST(mlock_range_rounds_to_the_containing_pages) {
        u64 first = 0;
        u64 last  = 0;

        // Linux: PAGE_ALIGN(len + (addr & ~PAGE_MASK)), start rounded down.
        ASTIA_CHECK(proc::syscalls::mlock_range(0x1800, 0x900, first, last));
        ASTIA_CHECK(first == 0x1000 && last == 0x3000);

        ASTIA_CHECK(proc::syscalls::mlock_range(0x1000, 0x1000, first, last));
        ASTIA_CHECK(first == 0x1000 && last == 0x2000);

        ASTIA_CHECK(!proc::syscalls::mlock_range(0x1000, -1, first, last));
    }

    ASTIA_TEST(mlock_zero_length_names_no_page_when_aligned) {
        u64 first = 0;
        u64 last  = 0;

        // PAGE_ALIGN(0 + offset): an aligned start leaves nothing to lock
        // (success), an unaligned one still names the containing page.
        ASTIA_CHECK(proc::syscalls::mlock_range(0xc000, 0, first, last));
        ASTIA_CHECK(first == 0xc000 && last == 0xc000);

        ASTIA_CHECK(proc::syscalls::mlock_range(0xc123, 0, first, last));
        ASTIA_CHECK(first == 0xc000 && last == 0xd000);
    }

    ASTIA_TEST(memory_advice_ranges_reject_wrapping_ranges) {
        u64 first = 0;
        u64 last  = 0;

        ASTIA_CHECK(!proc::syscalls::mlock_range(~u64{0}, 2, first, last));
        ASTIA_CHECK(!proc::syscalls::madvise_range(~u64{0} - 0xfff, 0x1000, first, last));
        ASTIA_CHECK(!proc::syscalls::madvise_range(~u64{0} - 0x7ff, 0x1000, first, last));
    }

    ASTIA_TEST(memory_advice_span_length_is_bounded_to_int64_max) {
        i64 length = 0;

        ASTIA_CHECK(proc::syscalls::advice_span_length(0x1000, 0x3000, length));
        ASTIA_CHECK(length == 0x2000);

        // A page-rounded range can land exactly on 2^63: the u64 span is
        // valid but the i64 range interface would see it as negative.
        u64 first = 0;
        u64 last  = 0;

        ASTIA_CHECK(proc::syscalls::madvise_range(0x1000, INT64_MAX, first, last));
        ASTIA_CHECK(last - first == 0x8000000000000000ull);
        ASTIA_CHECK(!proc::syscalls::advice_span_length(first, last, length));

        ASTIA_CHECK(!proc::syscalls::advice_span_length(0, ~u64{0}, length));

        // INT64_MAX itself still fits.
        ASTIA_CHECK(proc::syscalls::advice_span_length(0, 0x7fffffffffffffffull, length));
        ASTIA_CHECK(length == INT64_MAX);
    }
} // namespace
