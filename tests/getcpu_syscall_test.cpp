#include <astia/api/errno.h>
#include <astia/common.hpp>

#include "support/test.hpp"

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif

#include "../src/proc/syscalls/getcpu.cpp"

namespace {
    astia::sys::user_ptr<astia::u32> out_ptr(astia::u32* value) {
        return astia::sys::user_ptr<astia::u32>(
            static_cast<astia::u64>(reinterpret_cast<astia::usz>(value)));
    }

    astia::sys::user_ptr<astia::u8> null_cache() {
        return astia::sys::user_ptr<astia::u8>(0);
    }
} // namespace

ASTIA_TEST(getcpu_returns_current_cpu_and_default_numa_node) {
    astia::u32 cpu  = 0;
    astia::u32 node = 99;

    ASTIA_CHECK(astia::proc::syscalls::getcpu::invoke(out_ptr(&cpu), out_ptr(&node),
                                                      null_cache()) == 0);
    ASTIA_CHECK(cpu == astia::arch::cpu::current_index());
    ASTIA_CHECK(node == 0);
}

ASTIA_TEST(getcpu_accepts_optional_outputs) {
    astia::u32 cpu = 0;

    ASTIA_CHECK(astia::proc::syscalls::getcpu::invoke(out_ptr(&cpu),
                                                      astia::sys::user_ptr<astia::u32>(0),
                                                      null_cache()) == 0);
    ASTIA_CHECK(cpu == astia::arch::cpu::current_index());
    ASTIA_CHECK(astia::proc::syscalls::getcpu::invoke(astia::sys::user_ptr<astia::u32>(0),
                                                      out_ptr(&cpu), null_cache()) == 0);
    ASTIA_CHECK(cpu == 0);
}

namespace astia::proc {
    process* current_process() {
        return nullptr;
    }
} // namespace astia::proc

namespace astia::mm {
    bool address_space::attached() const {
        return false;
    }

    bool address_space::valid_user_range(u64, usz) const {
        return false;
    }

    bool address_space::validate(u64, usz, access) const {
        return false;
    }

    bool address_space::writable(vaddr_t) const {
        return false;
    }

    paddr_t address_space::translate(vaddr_t) const {
        return 0;
    }

    bool address_space::user_accessible(vaddr_t) const {
        return false;
    }

    allocator& kernel_frames() {
        static allocator instance;

        return instance;
    }
} // namespace astia::mm

namespace astia::proc {
    bool process::cow_fault(u64, bool) {
        return false;
    }
} // namespace astia::proc
