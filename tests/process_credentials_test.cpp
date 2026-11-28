#include <astia/api/errno.h>

#include "../src/proc/process.hpp"
#include "support/test.hpp"

namespace {
    using astia::u32;
    using astia::proc::process;

    constexpr u32 unchanged = static_cast<u32>(-1);

    template <typename Storage>
    process* make_process(Storage& storage) {
        return ::new (static_cast<void*>(&storage))
            process(astia::pid_from_raw(1), astia::pid_from_raw(0), "credential-test");
    }

    template <typename Storage>
    process* make_root_process(Storage& storage) {
        auto* p = make_process(storage);

        ASTIA_CHECK(p->uid() == 0);
        ASTIA_CHECK(p->euid() == 0);
        ASTIA_CHECK(p->gid() == 0);
        ASTIA_CHECK(p->egid() == 0);

        return p;
    }
} // namespace

ASTIA_TEST(setreuid_denies_unprivileged_euid_zero) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_root_process(storage);

    ASTIA_CHECK(p->setuid(1000) == 0);
    ASTIA_CHECK(p->uid() == 1000);
    ASTIA_CHECK(p->euid() == 1000);

    ASTIA_CHECK(p->setreuid(1000, 0) == -EPERM);
    ASTIA_CHECK(p->uid() == 1000);
    ASTIA_CHECK(p->euid() == 1000);

    ASTIA_CHECK(p->setreuid(unchanged, 0) == -EPERM);
    ASTIA_CHECK(p->euid() == 1000);

    ASTIA_CHECK(p->setreuid(0, unchanged) == -EPERM);
    ASTIA_CHECK(p->uid() == 1000);
}

ASTIA_TEST(setreuid_accepts_unprivileged_saved_set_effective) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_root_process(storage);

    ASTIA_CHECK(p->setreuid(1000, 0) == 0);
    ASTIA_CHECK(p->seteuid(1000) == 0);
    ASTIA_CHECK(p->uid() == 1000);
    ASTIA_CHECK(p->euid() == 1000);

    ASTIA_CHECK(p->setreuid(unchanged, 0) == 0);
    ASTIA_CHECK(p->uid() == 1000);
    ASTIA_CHECK(p->euid() == 0);
}

ASTIA_TEST(setreuid_denies_unprivileged_real_change) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_root_process(storage);

    ASTIA_CHECK(p->setuid(1000) == 0);

    ASTIA_CHECK(p->setreuid(1001, unchanged) == -EPERM);
    ASTIA_CHECK(p->setreuid(1001, 1001) == -EPERM);
    ASTIA_CHECK(p->uid() == 1000);
    ASTIA_CHECK(p->euid() == 1000);
}

ASTIA_TEST(setreuid_root_transitions_and_unchanged_sentinels) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_root_process(storage);

    ASTIA_CHECK(p->setreuid(unchanged, 1000) == 0);
    ASTIA_CHECK(p->uid() == 0);
    ASTIA_CHECK(p->euid() == 1000);

    ASTIA_CHECK(p->setreuid(unchanged, unchanged) == 0);
    ASTIA_CHECK(p->uid() == 0);
    ASTIA_CHECK(p->euid() == 1000);

    ASTIA_CHECK(p->seteuid(0) == 0);
    ASTIA_CHECK(p->setreuid(1234, 5678) == 0);
    ASTIA_CHECK(p->uid() == 1234);
    ASTIA_CHECK(p->euid() == 5678);
}

ASTIA_TEST(setreuid_clears_saved_set_when_real_is_set) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_root_process(storage);

    ASTIA_CHECK(p->setreuid(1000, 0) == 0);
    ASTIA_CHECK(p->seteuid(1000) == 0);
    ASTIA_CHECK(p->seteuid(0) == 0);

    ASTIA_CHECK(p->seteuid(1000) == 0);
    ASTIA_CHECK(p->setreuid(1000, unchanged) == 0);
    ASTIA_CHECK(p->seteuid(0) == -EPERM);
    ASTIA_CHECK(p->euid() == 1000);
}

ASTIA_TEST(setregid_denies_unprivileged_egid_zero) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_root_process(storage);

    ASTIA_CHECK(p->setgid(1000) == 0);
    ASTIA_CHECK(p->gid() == 1000);
    ASTIA_CHECK(p->egid() == 1000);

    ASTIA_CHECK(p->setregid(1000, 0) == -EPERM);
    ASTIA_CHECK(p->gid() == 1000);
    ASTIA_CHECK(p->egid() == 1000);

    ASTIA_CHECK(p->setregid(unchanged, 0) == -EPERM);
    ASTIA_CHECK(p->egid() == 1000);

    ASTIA_CHECK(p->setregid(0, unchanged) == -EPERM);
    ASTIA_CHECK(p->gid() == 1000);
}

ASTIA_TEST(setregid_accepts_unprivileged_saved_set_effective) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_root_process(storage);

    ASTIA_CHECK(p->setregid(1000, 0) == 0);
    ASTIA_CHECK(p->setegid(1000) == 0);
    ASTIA_CHECK(p->gid() == 1000);
    ASTIA_CHECK(p->egid() == 1000);

    ASTIA_CHECK(p->setregid(unchanged, 0) == 0);
    ASTIA_CHECK(p->gid() == 1000);
    ASTIA_CHECK(p->egid() == 0);
}

ASTIA_TEST(setregid_denies_unprivileged_real_change) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_root_process(storage);

    ASTIA_CHECK(p->setgid(1000) == 0);

    ASTIA_CHECK(p->setregid(1001, unchanged) == -EPERM);
    ASTIA_CHECK(p->setregid(1001, 1001) == -EPERM);
    ASTIA_CHECK(p->gid() == 1000);
    ASTIA_CHECK(p->egid() == 1000);
}

ASTIA_TEST(setregid_root_transitions_and_unchanged_sentinels) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_root_process(storage);

    ASTIA_CHECK(p->setregid(unchanged, 1000) == 0);
    ASTIA_CHECK(p->gid() == 0);
    ASTIA_CHECK(p->egid() == 1000);

    ASTIA_CHECK(p->setregid(unchanged, unchanged) == 0);
    ASTIA_CHECK(p->gid() == 0);
    ASTIA_CHECK(p->egid() == 1000);

    ASTIA_CHECK(p->setegid(0) == 0);
    ASTIA_CHECK(p->setregid(1234, 5678) == 0);
    ASTIA_CHECK(p->gid() == 1234);
    ASTIA_CHECK(p->egid() == 5678);
}

ASTIA_TEST(setregid_clears_saved_set_when_real_is_set) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_root_process(storage);

    ASTIA_CHECK(p->setregid(1000, 0) == 0);
    ASTIA_CHECK(p->setegid(1000) == 0);
    ASTIA_CHECK(p->setegid(0) == 0);

    ASTIA_CHECK(p->setegid(1000) == 0);
    ASTIA_CHECK(p->setregid(1000, unchanged) == 0);
    ASTIA_CHECK(p->setegid(0) == -EPERM);
    ASTIA_CHECK(p->egid() == 1000);
}
