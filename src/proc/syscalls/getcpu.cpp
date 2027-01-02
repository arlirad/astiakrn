#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>

#include "../../sys/user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct getcpu
        : sys::syscall_handler<getcpu, sys::syscall_id::getcpu, sys::syscall_mode::sync> {
        static i64 invoke(sys::user_ptr<u32> cpu, sys::user_ptr<u32> node,
                          sys::user_ptr<u8> cache) {
            (void) cache;

            if (!cpu.null()) {
                const u32 cpu_value = arch::cpu::current_index();

                const auto validated = cpu.validate();

                if (!validated || !sys::copy_out(validated.value.bytes(), &cpu_value))
                    return -EFAULT;
            }

            if (!node.null()) {
                const u32 numa_node = 0;

                const auto validated = node.validate();

                if (!validated || !sys::copy_out(validated.value.bytes(), &numa_node))
                    return -EFAULT;
            }

            return 0;
        }
    };
} // namespace astia::proc::syscalls
