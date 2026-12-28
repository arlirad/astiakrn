#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/common.hpp>
#include <astia/sysvars.hpp>

#include "../src/proc/limits.hpp"
#include "../src/proc/proc.hpp"
#include "../src/sys/syscall.hpp"
#include "../src/sys/syscalls/sysctl.cpp"
#include "power_syscall_host.hpp"
#include "support/test.hpp"

namespace {
    bool setup() {
        static bool ready = false;
        if (ready)
            return true;

        astia::proc::host_test::process_present = true;

        if (!astia::proc::register_process_limit_sysvars() ||
            !astia::sys::register_descriptor(
                &astia::sys::syscalls::sysctl::descriptor))
            return false;

        ready = true;

        return true;
    }

    astia::i64 call_sysctl(const char* path, void* value, astia::u64& length,
                           astia::u32 flags) {
        astia::arch::syscall_return image{};

        return astia::sys::dispatch(astia::sys::syscall_id::sysctl,
                                    reinterpret_cast<astia::u64>(path),
                                    reinterpret_cast<astia::u64>(value),
                                    reinterpret_cast<astia::u64>(&length), flags, 0, 0,
                                    image);
    }
} // namespace

ASTIA_TEST(sysctl_root_write_changes_effective_process_limit) {
    ASTIA_CHECK(setup());

    (void) astia::proc::current_process()->seteuid(0);

    const char path[] = "proc.max_processes";

    astia::u32 value   = 2048;
    astia::u64 length = sizeof value;

    ASTIA_CHECK(call_sysctl(path, &value, length, SYSCTL_WRITE) == 0);

    const auto entry = astia::sysvars::find(path);
    astia::u64 loaded = 0;

    ASTIA_CHECK(entry && astia::sysvars::load(entry.value, loaded));
    ASTIA_CHECK(loaded == value);
    ASTIA_CHECK(astia::proc::process_admission_limit() == value);

    value  = 0;
    length = sizeof value;

    ASTIA_CHECK(call_sysctl(path, &value, length, SYSCTL_READ) == 0);
    ASTIA_CHECK(length == sizeof value);
    ASTIA_CHECK(value == 2048);
}

ASTIA_TEST(sysctl_non_root_write_is_denied_and_value_is_unchanged) {
    ASTIA_CHECK(setup());

    (void) astia::proc::current_process()->seteuid(1);

    const char path[] = "proc.max_processes";

    astia::u32 value   = 4096;
    astia::u64 length = sizeof value;

    ASTIA_CHECK(call_sysctl(path, &value, length, SYSCTL_WRITE) == -EACCES);
    ASTIA_CHECK(astia::proc::process_admission_limit() == 2048);
}
