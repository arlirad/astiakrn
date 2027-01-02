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
    namespace {
        struct legacy_sigaction {
            uintptr_t handler;
            u32       mask;
            u32       flags;
            uintptr_t restorer;
        };

        static_assert(sizeof(legacy_sigaction) == 24);

        uintptr_t user_handler_value(const signal_disposition& disposition) {
            switch (disposition.action) {
            case signal_action::ignore:
                return ASTIA_SIG_IGN;
            case signal_action::handler:
                return reinterpret_cast<uintptr_t>(disposition.handler);
            case signal_action::default_action:
                return ASTIA_SIG_DFL;
            }

            return ASTIA_SIG_DFL;
        }
    }

    struct sigaction : sys::syscall_handler<sigaction, sys::syscall_id::sigaction,
                                            sys::syscall_mode::sync> {
        static i64 invoke(i32 value, sys::user_ptr<struct astia_sigaction> next_ptr,
                          sys::user_ptr<struct astia_sigaction> old_ptr) {
            auto mapped_signal = mapper<signal_number>::from(value);

            if (!mapped_signal || !valid_signal(mapped_signal.value))
                return -EINVAL;

            const auto signal = mapped_signal.value;
            auto*      owner  = current_process();
            if (owner == nullptr)
                return -ESRCH;

            // Materialize and validate the requested disposition before producing
            // old-action output.  Besides giving invalid actions precedence over
            // a bad old pointer, this keeps a failed change from having any
            // observable output or state effect.
            signal_disposition next_disposition{};

            if (!next_ptr.null()) {
                const auto next_range = next_ptr.validate();

                struct astia_sigaction next {};

                if (!next_range || !sys::copy_in(&next, next_range.value.bytes()))
                    return -EFAULT;

                legacy_sigaction legacy{};

                if (!sys::copy_in(&legacy, span<u8>::bytes(next_range.value.address(),
                                                           sizeof(legacy))))
                    return -EFAULT;

                const bool current_restorer_valid =
                    next.restorer != 0 && sys::user_code_ptr_ok(next.restorer);
                const bool legacy_restorer_valid =
                    legacy.restorer != 0 && sys::user_code_ptr_ok(legacy.restorer);
                const bool legacy_layout =
                    owner->signals().legacy_abi() ||
                    (!current_restorer_valid && legacy_restorer_valid);

                if (legacy_layout) {
                    owner->signals().set_legacy_abi();

                    next.handler  = legacy.handler;
                    next.mask     = {legacy.mask, 0};
                    next.flags    = legacy.flags;
                    next.restorer = legacy.restorer;
                }

                if (next.handler == ASTIA_SIG_IGN) {
                    next_disposition.action = signal_action::ignore;
                }
                else if (next.handler != ASTIA_SIG_DFL) {
                    next_disposition.action = signal_action::handler;
                    next_disposition.handler =
                        reinterpret_cast<signal_handler>(next.handler);
                    next_disposition.restorer = next.restorer;
                    next_disposition.mask     = next.mask.mask;
                    next_disposition.rt_mask  = next.mask.rt_mask;
                    next_disposition.flags    = next.flags;

                    if (next_disposition.restorer == 0 ||
                        !sys::user_code_ptr_ok(next_disposition.restorer))
                        return -EFAULT;
                }

                if (is_uncatchable(signal))
                    return -EINVAL;
            }

            const auto old = owner->signals().disposition(signal);

            if (!old_ptr.null()) {
                const auto             old_range = old_ptr.validate();
                struct astia_sigaction out;

                fill_zero(&out, sizeof out);

                out.handler  = user_handler_value(old);
                out.mask     = {old.mask, old.rt_mask};
                out.flags    = old.flags;
                out.restorer = old.restorer;

                if (!old_range)
                    return -EFAULT;

                if (owner->signals().legacy_abi()) {
                    legacy_sigaction legacy{
                        .handler  = out.handler,
                        .mask     = out.mask.mask,
                        .flags    = out.flags,
                        .restorer = out.restorer,
                    };

                    if (!sys::copy_out(
                            span<u8>::bytes(old_range.value.address(), sizeof(legacy)),
                            &legacy))
                        return -EFAULT;
                }
                else if (!sys::copy_out(old_range.value.bytes(), &out)) {
                    return -EFAULT;
                }
            }

            if (!next_ptr.null() &&
                !owner->change_signal_disposition(signal, next_disposition))
                return -EINVAL;

            return 0;
        }
    };
} // namespace astia::proc::syscalls
