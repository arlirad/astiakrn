#include <astia/api/errno.h>
#include <astia/api/signal.h>
#include <astia/memory.hpp>

#include "../../proc.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct sigpending : sys::syscall_handler<sigpending, sys::syscall_id::sigpending,
                                             sys::syscall_mode::sync> {
        static i64 invoke(sys::user_ptr<astia_sigset_t> set_ptr) {
            auto* owner = current_process();
            auto* self  = current_thread();

            if (owner == nullptr || self == nullptr)
                return -ESRCH;

            const auto range = set_ptr.validate();
            if (!range)
                return -EFAULT;

            // Presence only: the classic half is one bit per signal and the
            // realtime half reports a number, never multiplicity.
            astia_sigset_t value;

            fill_zero(&value, sizeof value);

            value.mask = (self->signals().pending() | owner->signals().pending()) &
                         self->signals().blocked();
            value.rt_mask =
                (self->signals().rt_pending() | owner->signals().rt_pending()) &
                self->signals().rt_blocked();

            if (owner->signals().legacy_abi()) {
                const auto bytes = span<u8>::bytes(set_ptr.address(), sizeof(value.mask));

                return sys::user_span_ok(bytes) && sys::copy_out(bytes, &value.mask)
                           ? 0
                           : -EFAULT;
            }

            return sys::copy_out(range.value.bytes(), &value) ? 0 : -EFAULT;
        }
    };
} // namespace astia::proc::syscalls
