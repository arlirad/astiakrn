#include <astia/api/errno.h>
#include <astia/api/signal.h>
#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/memory.hpp>

#include "../../mapping.hpp"
#include "../../proc.hpp"
#include "../../scheduler.hpp"
#include "syscall.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct sigprocmask : sys::syscall_handler<sigprocmask, sys::syscall_id::sigprocmask,
                                              sys::syscall_mode::sync> {
        static i64 invoke(i32 how, sys::user_ptr<astia_sigset_t> set_ptr,
                          sys::user_ptr<astia_sigset_t> old_ptr) {
            auto* self = current_thread();
            if (self == nullptr)
                return -ESRCH;

            auto operation = mapper<signal_mask_operation>::from(how);
            if (!operation)
                return -EINVAL;

            auto*          owner      = current_process();

            const bool     legacy_abi = owner != nullptr && owner->signals().legacy_abi();

            astia_sigset_t set{};

            if (legacy_abi) {
                set.mask = static_cast<u32>(set_ptr.address());
            }
            else if (!set_ptr.null()) {
                const auto set_range = set_ptr.validate();

                if (!set_range || !sys::copy_in(&set, set_range.value.bytes()))
                    return -EFAULT;
            }

            if (!old_ptr.null()) {
                const auto old_range = old_ptr.validate();

                astia_sigset_t old;

                fill_zero(&old, sizeof old);

                old.mask    = self->signals().blocked();
                old.rt_mask = self->signals().rt_blocked();

                if (legacy_abi) {
                    const auto bytes =
                        span<u8>::bytes(old_ptr.address(), sizeof(old.mask));

                    if (!sys::user_span_ok(bytes) || !sys::copy_out(bytes, &old.mask))
                        return -EFAULT;
                }
                else if (!old_range || !sys::copy_out(old_range.value.bytes(), &old)) {
                    return -EFAULT;
                }
            }

            switch (operation.value) {
            case signal_mask_operation::block:
                self->signals().block(set.mask);
                self->signals().block_rt(set.rt_mask);
                break;
            case signal_mask_operation::unblock:
                self->signals().unblock(set.mask);
                self->signals().unblock_rt(set.rt_mask);
                break;
            case signal_mask_operation::setmask:
                self->signals().set_blocked(set.mask);
                self->signals().set_rt_blocked(set.rt_mask);
                break;
            }

            return 0;
        }
    };
} // namespace astia::proc::syscalls
