// The times handler reports elapsed ticks plus this process's accumulated
// user/system CPU ticks.  The scheduler accounting is exercised separately;
// this test pins the syscall boundary: field mapping, NULL output, and the
// error ordering for a missing process, a stopped timer, and a bad pointer
// destination.
//
// Real: the handler (times.cpp), user_ptr validation, copy_out.
// Stubbed: the timer (arch::timer_hz/timer_ticks), current_cpu_usage, the
// current process (NULL, the kernel-client path) and the page-map helpers
// that path never reaches.
// Not involved: the syscall entry trap, the ABI decoder, the scheduler.

#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/mm/address_space.hpp>
#include <astia/mm/frame_allocator.hpp>

#include "support/test.hpp"

// support/test.hpp pulls in the host <stdio.h>, whose renameat2 flags collide
// with the ABI enum in <astia/api/aio.h> (same workaround as
// syscall_handler_prototype_test.cpp).
#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif

#include "../src/proc/syscalls/process/times.cpp"

namespace {
    astia::u32             timer_frequency      = 0;
    astia::u64             timer_count          = 0;
    bool                   usage_available      = true;
    astia::proc::cpu_usage recorded             = {};
    int                    address_space_probes = 0;

    constexpr astia::u64 garbage = 9;

    void reset(astia::u32 hz, astia::u64 ticks, astia::u64 user_ticks,
               astia::u64 system_ticks) {
        timer_frequency      = hz;
        timer_count          = ticks;
        usage_available      = true;
        recorded             = {user_ticks, system_ticks};
        address_space_probes = 0;
    }

    astia::sys::user_ptr<astia_tms> out_ptr(astia_tms* value) {
        return astia::sys::user_ptr<astia_tms>(
            static_cast<astia::u64>(reinterpret_cast<astia::usz>(value)));
    }

    astia::i64 call(astia_tms* value) {
        return astia::proc::syscalls::times::invoke(out_ptr(value));
    }

    bool untouched(const astia_tms& value) {
        return value.elapsed_ticks == garbage && value.utime_ticks == garbage &&
               value.stime_ticks == garbage && value.cutime_ticks == garbage &&
               value.cstime_ticks == garbage && value.tick_hz == garbage &&
               value.reserved == garbage;
    }
} // namespace

namespace astia::arch {
    u32 timer_hz() {
        return timer_frequency;
    }

    u64 timer_ticks();

    u64 timer_ns() {
        const u32 hz = timer_hz();

        return hz == 0 ? 0 : (timer_ticks() * 1'000'000'000ull) / hz;
    }

    u32 timer_resolution_ns() {
        const u32 hz = timer_hz();

        return hz == 0 ? 0 : (1'000'000'000u + hz - 1) / hz;
    }

    u64 timer_ticks() {
        return timer_count;
    }
} // namespace astia::arch

namespace astia::proc {
    process* current_process() {
        return nullptr;
    }

    bool current_cpu_usage(cpu_usage& usage) {
        if (!usage_available)
            return false;

        usage = recorded;

        return true;
    }
} // namespace astia::proc

namespace astia::mm {
    bool address_space::attached() const {
        ++address_space_probes;

        return false;
    }

    bool address_space::valid_user_range(u64, usz) const {
        ++address_space_probes;

        return false;
    }

    bool address_space::validate(u64, usz, access) const {
        ++address_space_probes;

        return false;
    }

    bool address_space::writable(vaddr_t) const {
        ++address_space_probes;

        return false;
    }

    paddr_t address_space::translate(vaddr_t) const {
        ++address_space_probes;

        return 0;
    }

    bool address_space::user_accessible(vaddr_t) const {
        ++address_space_probes;

        return false;
    }

    frame_allocator& kernel_frames() {
        ++address_space_probes;

        static frame_allocator instance;

        return instance;
    }
} // namespace astia::mm

namespace astia::proc {
    bool process::cow_fault(u64, bool) {
        ++address_space_probes;

        return false;
    }
} // namespace astia::proc

ASTIA_TEST(times_reports_elapsed_and_process_ticks) {
    reset(100, 1234, 7, 3);

    astia_tms value = {garbage, garbage, garbage, garbage, garbage, garbage, garbage};

    ASTIA_CHECK(call(&value) == 0);
    ASTIA_CHECK(value.elapsed_ticks == 1234);
    ASTIA_CHECK(value.utime_ticks == 7);
    ASTIA_CHECK(value.stime_ticks == 3);
    ASTIA_CHECK(value.cutime_ticks == 0);
    ASTIA_CHECK(value.cstime_ticks == 0);
    ASTIA_CHECK(value.tick_hz == 100);
    ASTIA_CHECK(value.reserved == 0);
    ASTIA_CHECK(address_space_probes == 0);
}

ASTIA_TEST(times_null_output_still_reports_success) {
    reset(1000, 55, 1, 2);

    ASTIA_CHECK(call(nullptr) == 0);
    ASTIA_CHECK(address_space_probes == 0);
}

ASTIA_TEST(times_missing_process_is_esrch) {
    reset(100, 1234, 7, 3);

    usage_available = false;

    astia_tms value = {garbage, garbage, garbage, garbage, garbage, garbage, garbage};

    ASTIA_CHECK(call(&value) == -ESRCH);
    ASTIA_CHECK(untouched(value));
}

ASTIA_TEST(times_stopped_timer_is_eio) {
    reset(0, 1234, 7, 3);

    astia_tms value = {garbage, garbage, garbage, garbage, garbage, garbage, garbage};

    ASTIA_CHECK(call(&value) == -EIO);
    ASTIA_CHECK(untouched(value));
}

ASTIA_TEST(times_error_does_not_poison_the_next_call) {
    reset(0, 1234, 7, 3);

    astia_tms value = {garbage, garbage, garbage, garbage, garbage, garbage, garbage};

    ASTIA_CHECK(call(&value) == -EIO);

    timer_frequency = 100;

    ASTIA_CHECK(call(&value) == 0);
    ASTIA_CHECK(value.elapsed_ticks == 1234);
    ASTIA_CHECK(value.tick_hz == 100);
}
