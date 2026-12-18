#include "../src/proc/syscalls/memory/memory_advice.hpp"
#include "support/test.hpp"

// Argument validation for the memory-residency syscalls: the accepted
// mlockall flag combinations and madvise advices are pure predicates, so
// they run on the host without a process or a page map.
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
    }

    ASTIA_TEST(madvise_rejects_unknown_advice) {
        ASTIA_CHECK(!proc::syscalls::valid_madvise_advice(7));
        ASTIA_CHECK(!proc::syscalls::valid_madvise_advice(0x7fffffffu));
    }
} // namespace
