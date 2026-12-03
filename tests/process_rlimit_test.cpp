#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/proc/user_layout.hpp>
#include <astia/resource_limits.hpp>

#include "../src/proc/process.hpp"
#include "support/test.hpp"

namespace {
    using astia::proc::process;

    constexpr astia::u64 infinity = ~astia::u64{0};

    template <typename Storage>
    process* make_process(Storage& storage) {
        return ::new (static_cast<void*>(&storage))
            process(astia::pid_from_raw(1), astia::pid_from_raw(0), "rlimit-test");
    }
} // namespace

ASTIA_TEST(process_getrlimit_reports_every_recognised_resource) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    for (astia::i32 resource = 0; resource < RLIMIT_NLIMITS; ++resource) {
        astia_rlimit value{};

        ASTIA_CHECK(p->get_rlimit(resource, &value) == 0);
        ASTIA_CHECK(value.current <= value.maximum);
    }

    astia_rlimit value{};

    ASTIA_CHECK(p->get_rlimit(RLIMIT_STACK, &value) == 0);
    ASTIA_CHECK(value.current == astia::proc::user_stack_default_bytes);
    ASTIA_CHECK(value.maximum == astia::proc::user_stack_bytes);

    ASTIA_CHECK(p->get_rlimit(RLIMIT_CORE, &value) == 0);
    ASTIA_CHECK(value.current == 0);
    ASTIA_CHECK(value.maximum == 0);

    ASTIA_CHECK(p->get_rlimit(RLIMIT_FSIZE, &value) == 0);
    ASTIA_CHECK(value.current == infinity);
    ASTIA_CHECK(value.maximum == infinity);

    ASTIA_CHECK(p->get_rlimit(RLIMIT_NPROC, &value) == 0);
    ASTIA_CHECK(value.current == astia::resource_limits::policy::process_rlimit);
    ASTIA_CHECK(value.maximum == astia::resource_limits::policy::process_rlimit);

    ASTIA_CHECK(p->get_rlimit(RLIMIT_NLIMITS, &value) == -EINVAL);
    ASTIA_CHECK(p->get_rlimit(-1, &value) == -EINVAL);
    ASTIA_CHECK(p->get_rlimit(RLIMIT_NOFILE, nullptr) == -EFAULT);
}

ASTIA_TEST(process_setrlimit_lowering_is_visible_on_the_next_get) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    ASTIA_CHECK(p->setuid(1000) == 0);

    ASTIA_CHECK(p->set_rlimit(RLIMIT_NOFILE, astia_rlimit{16, 32}) == 0);
    ASTIA_CHECK(p->set_rlimit(RLIMIT_STACK, astia_rlimit{65536, 131072}) == 0);
    ASTIA_CHECK(p->set_rlimit(RLIMIT_FSIZE, astia_rlimit{4096, 8192}) == 0);
    ASTIA_CHECK(p->set_rlimit(RLIMIT_NPROC, astia_rlimit{8, 16}) == 0);

    astia_rlimit value{};

    ASTIA_CHECK(p->get_rlimit(RLIMIT_NOFILE, &value) == 0);
    ASTIA_CHECK(value.current == 16 && value.maximum == 32);

    ASTIA_CHECK(p->get_rlimit(RLIMIT_STACK, &value) == 0);
    ASTIA_CHECK(value.current == 65536 && value.maximum == 131072);

    ASTIA_CHECK(p->get_rlimit(RLIMIT_FSIZE, &value) == 0);
    ASTIA_CHECK(value.current == 4096 && value.maximum == 8192);

    ASTIA_CHECK(p->get_rlimit(RLIMIT_NPROC, &value) == 0);
    ASTIA_CHECK(value.current == 8 && value.maximum == 16);

    ASTIA_CHECK(p->stack_mapping_bytes() == 65536);
}

ASTIA_TEST(process_setrlimit_unprivileged_cannot_raise_the_hard_limit) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    ASTIA_CHECK(p->setuid(1000) == 0);

    ASTIA_CHECK(p->set_rlimit(RLIMIT_STACK, astia_rlimit{65536, 131072}) == 0);
    ASTIA_CHECK(p->set_rlimit(RLIMIT_FSIZE, astia_rlimit{4096, 8192}) == 0);
    ASTIA_CHECK(p->set_rlimit(RLIMIT_NPROC, astia_rlimit{8, 16}) == 0);

    ASTIA_CHECK(p->set_rlimit(RLIMIT_STACK, astia_rlimit{65536, 262144}) == -EPERM);
    ASTIA_CHECK(p->set_rlimit(RLIMIT_FSIZE, astia_rlimit{4096, infinity}) == -EPERM);
    ASTIA_CHECK(p->set_rlimit(RLIMIT_NPROC, astia_rlimit{8, 32}) == -EPERM);

    astia_rlimit value{};

    ASTIA_CHECK(p->get_rlimit(RLIMIT_STACK, &value) == 0);
    ASTIA_CHECK(value.maximum == 131072);
    ASTIA_CHECK(p->get_rlimit(RLIMIT_FSIZE, &value) == 0);
    ASTIA_CHECK(value.maximum == 8192);
    ASTIA_CHECK(p->get_rlimit(RLIMIT_NPROC, &value) == 0);
    ASTIA_CHECK(value.maximum == 16);
}

ASTIA_TEST(process_setrlimit_privileged_may_restore_the_hard_limit) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    ASTIA_CHECK(p->set_rlimit(RLIMIT_NOFILE, astia_rlimit{16, 32}) == 0);
    ASTIA_CHECK(p->set_rlimit(RLIMIT_NOFILE,
                              astia_rlimit{16, astia::proc::max_process_fds}) == 0);

    astia_rlimit value{};

    ASTIA_CHECK(p->get_rlimit(RLIMIT_NOFILE, &value) == 0);
    ASTIA_CHECK(value.maximum == astia::proc::max_process_fds);
}

ASTIA_TEST(process_setrlimit_rejects_soft_above_hard_for_every_resource) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    for (astia::i32 resource = 0; resource < RLIMIT_NLIMITS; ++resource) {
        ASTIA_CHECK(p->set_rlimit(resource, astia_rlimit{2, 1}) == -EINVAL);
    }

    ASTIA_CHECK(p->set_rlimit(RLIMIT_NLIMITS, astia_rlimit{1, 1}) == -EINVAL);
    ASTIA_CHECK(p->set_rlimit(-1, astia_rlimit{1, 1}) == -EINVAL);
}

ASTIA_TEST(process_setrlimit_fixed_resources_reject_changes) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    ASTIA_CHECK(p->set_rlimit(RLIMIT_CORE, astia_rlimit{0, 0}) == 0);
    ASTIA_CHECK(p->set_rlimit(RLIMIT_CORE, astia_rlimit{1, 1}) == -EPERM);

    ASTIA_CHECK(p->set_rlimit(RLIMIT_CPU, astia_rlimit{infinity, infinity}) == 0);
    ASTIA_CHECK(p->set_rlimit(RLIMIT_CPU, astia_rlimit{1, 1}) == -EPERM);
}
