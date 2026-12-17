#include <astia/arch/user_layout.hpp>

#include "support/test.hpp"

namespace {
    using namespace astia;

    struct policy_without_the_flag {};

    struct policy_with_a_resident_stack {
        inline static constexpr bool stack_must_be_resident = true;
    };

    struct policy_with_a_lazy_stack {
        inline static constexpr bool stack_must_be_resident = false;
    };

    struct policy_with_a_runtime_flag {
        static bool stack_must_be_resident;
    };

    bool policy_with_a_runtime_flag::stack_must_be_resident = true;

    ASTIA_TEST(user_layout_stack_residency_defaults_to_lazy) {
        ASTIA_CHECK(!arch::stack_must_be_resident<policy_without_the_flag>());
    }

    ASTIA_TEST(user_layout_stack_residency_reads_the_flag) {
        ASTIA_CHECK(arch::stack_must_be_resident<policy_with_a_resident_stack>());
        ASTIA_CHECK(!arch::stack_must_be_resident<policy_with_a_lazy_stack>());
    }

    ASTIA_TEST(user_layout_stack_residency_ignores_a_runtime_flag) {
        ASTIA_CHECK(!arch::stack_must_be_resident<policy_with_a_runtime_flag>());
    }

    ASTIA_TEST(user_layout_stack_residency_matches_the_selected_policy) {
        if constexpr (requires { arch::user_layout_policy::stack_must_be_resident; })
            ASTIA_CHECK(arch::stack_must_be_resident<arch::user_layout_policy>() ==
                        arch::user_layout_policy::stack_must_be_resident);
        else
            ASTIA_CHECK(!arch::stack_must_be_resident<arch::user_layout_policy>());
    }
} // namespace
