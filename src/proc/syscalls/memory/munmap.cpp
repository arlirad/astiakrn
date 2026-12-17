#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/core/task.hpp>
#include <astia/fs.hpp>
#include <astia/log.hpp>
#include <astia/mm/heap.hpp>
#include <astia/proc/user_layout.hpp>

#include "../../../ipc/futex.hpp"
#include "../../../ipc/mapping.hpp"
#include "../../mapping.hpp"
#include "../../proc.hpp"
#include "../../scheduler.hpp"
#include "syscall.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>
namespace astia::proc::syscalls {
    struct munmap : sys::syscall_handler<munmap, sys::syscall_id::munmap,
                                         sys::syscall_mode::async> {
        static core::task<i64> invoke(u64 addr, i64 len) {
            auto* process = current_process();
            if (process == nullptr)
                co_return -ESRCH;

            if (len <= 0)
                co_return -EINVAL;

            const u64 length = static_cast<u64>(len);

            // The user half comes from the layout policy, not kernel_base
            // (0 on unified-address-space ports such as ppc32).  Null is
            // never a valid mapping address here: the VMA placer refuses it.
            if (addr == 0 || !is_user_address_range(addr, length))
                co_return -EINVAL;

            co_return process->unmap(addr, static_cast<usz>(length));
        }
    };
} // namespace astia::proc::syscalls
