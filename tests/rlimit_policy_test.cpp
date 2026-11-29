#include <astia/api/errno.h>
#include <astia/api/syscalls.h>

#include "../src/proc/rlimit_policy.hpp"
#include "support/test.hpp"

namespace {
    using astia::proc::evaluate_rlimit;
    using astia::proc::read_rlimit;
    using astia::proc::rlimit_documented_default;
    using astia::proc::rlimit_policy_result;
    using astia::proc::rlimit_policy_state;
    using astia::proc::rlimit_stack_mapping_bytes;

    constexpr astia::u64 infinity = ~astia::u64{0};

    rlimit_policy_state state(astia::u64 soft, astia::u64 hard) {
        return {
            astia_rlimit{soft, hard},
            astia_rlimit{soft, hard},
            astia_rlimit{astia::proc::user_stack_bytes, astia::proc::user_stack_bytes},
            astia_rlimit{infinity, infinity},
            astia_rlimit{astia::proc::rlimit_nproc_ceiling,
                         astia::proc::rlimit_nproc_ceiling},
            0,
            1024};
    }

    bool accepted(const rlimit_policy_result& result, astia::u64 soft, astia::u64 hard) {
        return result && result.value.current == soft && result.value.maximum == hard;
    }
} // namespace

ASTIA_TEST(rlimit_privileged_may_raise_nofile_hard_limit) {
    const auto current = state(32, 32);

    ASTIA_CHECK(accepted(
        evaluate_rlimit(RLIMIT_NOFILE, astia_rlimit{64, 64}, current, true), 64, 64));
    ASTIA_CHECK(accepted(
        evaluate_rlimit(RLIMIT_NOFILE, astia_rlimit{32, 1024}, current, true), 32, 1024));
}

ASTIA_TEST(rlimit_unprivileged_may_not_raise_nofile_hard_limit) {
    const auto current = state(32, 32);

    ASTIA_CHECK(
        evaluate_rlimit(RLIMIT_NOFILE, astia_rlimit{64, 64}, current, false).error ==
        -EPERM);
    ASTIA_CHECK(accepted(
        evaluate_rlimit(RLIMIT_NOFILE, astia_rlimit{16, 32}, current, false), 16, 32));
}

ASTIA_TEST(rlimit_privileged_may_raise_address_space_hard_limit) {
    const auto current = state(32, 32);

    ASTIA_CHECK(accepted(evaluate_rlimit(RLIMIT_AS, astia_rlimit{64, 64}, current, true),
                         64, 64));
    ASTIA_CHECK(accepted(
        evaluate_rlimit(RLIMIT_AS, astia_rlimit{infinity, infinity}, current, true),
        infinity, infinity));
}

ASTIA_TEST(rlimit_unprivileged_may_not_raise_address_space_hard_limit) {
    const auto current = state(32, 32);

    ASTIA_CHECK(evaluate_rlimit(RLIMIT_AS, astia_rlimit{64, 64}, current, false).error ==
                -EPERM);
    ASTIA_CHECK(accepted(evaluate_rlimit(RLIMIT_AS, astia_rlimit{16, 32}, current, false),
                         16, 32));
}

ASTIA_TEST(rlimit_rejects_soft_limit_above_hard_limit) {
    const auto current = state(32, 32);

    for (const bool privileged : {false, true}) {
        ASTIA_CHECK(
            evaluate_rlimit(RLIMIT_NOFILE, astia_rlimit{64, 32}, current, privileged)
                .error == -EINVAL);
        ASTIA_CHECK(
            evaluate_rlimit(RLIMIT_AS, astia_rlimit{64, 32}, current, privileged).error ==
            -EINVAL);
    }
}

ASTIA_TEST(rlimit_rejects_nofile_hard_limit_above_kernel_maximum) {
    const auto current = state(32, 32);

    for (const bool privileged : {false, true}) {
        ASTIA_CHECK(
            evaluate_rlimit(RLIMIT_NOFILE, astia_rlimit{32, 1025}, current, privileged)
                .error == -EINVAL);
        ASTIA_CHECK(evaluate_rlimit(RLIMIT_NOFILE, astia_rlimit{infinity, infinity},
                                    current, privileged)
                        .error == -EINVAL);
    }
}

ASTIA_TEST(rlimit_rejects_address_space_below_mapped_bytes) {
    auto current = state(32, 32);

    current.address_space = astia_rlimit{64, 1024};
    current.mapped_bytes  = 64;

    const astia_rlimit request{32, 512};

    for (const bool privileged : {false, true}) {
        ASTIA_CHECK(evaluate_rlimit(RLIMIT_AS, request, current, privileged).error ==
                    -EINVAL);
    }
}

ASTIA_TEST(rlimit_rejects_unknown_resources) {
    const auto current = state(32, 32);

    for (const bool privileged : {false, true}) {
        ASTIA_CHECK(
            evaluate_rlimit(RLIMIT_NLIMITS, astia_rlimit{1, 1}, current, privileged)
                .error == -EINVAL);
        ASTIA_CHECK(evaluate_rlimit(-1, astia_rlimit{1, 1}, current, privileged).error ==
                    -EINVAL);
    }
}

ASTIA_TEST(rlimit_reports_documented_defaults_for_fixed_resources) {
    const auto current = state(32, 32);

    for (astia::i32 resource = 0; resource < RLIMIT_NLIMITS; ++resource) {
        astia_rlimit value{};

        ASTIA_CHECK(read_rlimit(resource, current, value));
        ASTIA_CHECK(value.current <= value.maximum);

        if (!astia::proc::rlimit_is_stored(resource)) {
            const astia_rlimit fixed = rlimit_documented_default(resource);

            ASTIA_CHECK(value.current == fixed.current);
            ASTIA_CHECK(value.maximum == fixed.maximum);
        }
    }
}

ASTIA_TEST(rlimit_fixed_resources_accept_only_the_documented_value) {
    const auto current = state(32, 32);

    ASTIA_CHECK(evaluate_rlimit(RLIMIT_CORE, astia_rlimit{0, 0}, current, true));
    ASTIA_CHECK(evaluate_rlimit(RLIMIT_CORE, astia_rlimit{0, 0}, current, false));
    ASTIA_CHECK(evaluate_rlimit(RLIMIT_CORE, astia_rlimit{1, 1}, current, true).error ==
                -EPERM);

    ASTIA_CHECK(
        evaluate_rlimit(RLIMIT_CPU, astia_rlimit{infinity, infinity}, current, true));
    ASTIA_CHECK(evaluate_rlimit(RLIMIT_CPU, astia_rlimit{1, 1}, current, true).error ==
                -EPERM);
}

ASTIA_TEST(rlimit_unprivileged_may_lower_stack_and_fsize_hard_limits) {
    auto current = state(32, 32);

    current.stack     = astia_rlimit{131072, 262144};
    current.file_size = astia_rlimit{infinity, infinity};

    ASTIA_CHECK(accepted(
        evaluate_rlimit(RLIMIT_STACK, astia_rlimit{65536, 131072}, current, false), 65536,
        131072));
    ASTIA_CHECK(
        accepted(evaluate_rlimit(RLIMIT_FSIZE, astia_rlimit{4096, 8192}, current, false),
                 4096, 8192));
}

ASTIA_TEST(rlimit_unprivileged_may_not_raise_stack_fsize_or_nproc_hard_limits) {
    auto current = state(32, 32);

    current.stack         = astia_rlimit{65536, 131072};
    current.file_size     = astia_rlimit{4096, 8192};
    current.process_count = astia_rlimit{8, 16};

    ASTIA_CHECK(evaluate_rlimit(RLIMIT_STACK, astia_rlimit{65536, 262144}, current, false)
                    .error == -EPERM);
    ASTIA_CHECK(
        evaluate_rlimit(RLIMIT_FSIZE, astia_rlimit{4096, 16384}, current, false).error ==
        -EPERM);
    ASTIA_CHECK(
        evaluate_rlimit(RLIMIT_NPROC, astia_rlimit{8, 32}, current, false).error ==
        -EPERM);
}

ASTIA_TEST(rlimit_privileged_may_restore_hard_limits_to_the_ceiling) {
    auto current = state(32, 32);

    current.stack         = astia_rlimit{65536, 131072};
    current.file_size     = astia_rlimit{4096, 8192};
    current.process_count = astia_rlimit{8, 16};

    ASTIA_CHECK(
        accepted(evaluate_rlimit(RLIMIT_STACK,
                                 astia_rlimit{65536, astia::proc::rlimit_stack_ceiling},
                                 current, true),
                 65536, astia::proc::rlimit_stack_ceiling));
    ASTIA_CHECK(accepted(
        evaluate_rlimit(RLIMIT_FSIZE, astia_rlimit{4096, infinity}, current, true), 4096,
        infinity));
    ASTIA_CHECK(accepted(
        evaluate_rlimit(RLIMIT_NPROC, astia_rlimit{8, astia::proc::rlimit_nproc_ceiling},
                        current, true),
        8, astia::proc::rlimit_nproc_ceiling));
}

ASTIA_TEST(rlimit_rejects_soft_limit_above_hard_for_every_resource) {
    const auto current = state(32, 32);

    for (astia::i32 resource = 0; resource < RLIMIT_NLIMITS; ++resource) {
        for (const bool privileged : {false, true}) {
            ASTIA_CHECK(evaluate_rlimit(resource, astia_rlimit{2, 1}, current, privileged)
                            .error == -EINVAL);
        }
    }
}

ASTIA_TEST(rlimit_stack_mapping_rounds_down_to_pages) {
    constexpr astia::u64 page = astia::mm::page_size;

    ASTIA_CHECK(rlimit_stack_mapping_bytes(page + 1) == page);
    ASTIA_CHECK(rlimit_stack_mapping_bytes(astia::proc::user_stack_bytes + page) ==
                astia::proc::user_stack_bytes);
    ASTIA_CHECK(rlimit_stack_mapping_bytes(0) == 0);
}
