#include <astia/api/errno.h>
#include <astia/api/signal.h>
#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/layout.hpp>

#include "../../mapping.hpp"
#include "../../proc.hpp"
#include "../../scheduler.hpp"
#include "syscall.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct sigreturn : sys::syscall_handler<sigreturn, sys::syscall_id::sigreturn,
                                            sys::syscall_mode::sync> {
        static i64 invoke(sys::syscall_trap trap, sys::user_ptr<u8> context) {
            constexpr usz capacity = arch::max_signal_context_bytes;

            alignas(16) u8 storage[capacity]{};

            const usz bytes = arch::signal_context_bytes();

            if (bytes == 0 || bytes > capacity)
                return -EFAULT;

            arch::signal_restore_state state{};

            u64 restored_context = 0;

            if (!context.null() &&
                sys::copy_in(storage, span<u8>::bytes(context.address(), bytes))) {
                state = arch::validate_signal_context(storage);

                if (state.valid)
                    restored_context = context.address();
            }

            // The restorer frame is authoritative: a restorer entered from
            // the handler's return address finds the saved context at a fixed
            // offset above its stack pointer.  Fall back to that slot when the
            // argument is missing or unusable: the trampoline forwards a
            // caller-saved register that the handler may have clobbered, and
            // the port has no other way for the restorer to name the context.
            if (!state.valid && arch::signal_context_stack_offset != 0) {
                const u64 stack = trap.image.stack_pointer();
                const u64 slot  = stack + arch::signal_context_stack_offset;

                if (stack != 0 && slot > stack &&
                    sys::copy_in(storage, span<u8>::bytes(slot, bytes))) {
                    state = arch::validate_signal_context(storage);

                    if (state.valid)
                        restored_context = slot;
                }
            }

            if (!state.valid)
                return -EFAULT;

            if (state.faults) {
                if (auto* self = current_thread()) {
                    if (auto* owner = self->owner())
                        owner->terminate_for_signal(signal_number::segv, self);

                    self->exit(reinterpret_cast<void*>(static_cast<usz>(
                        wait_signal_exit_status(static_cast<u8>(signal_number::segv)))));
                    __builtin_unreachable();
                }

                return -ESRCH;
            }

            const i64 resumed = trap.image.restore_signal(storage);

            if (auto* self = current_thread()) {
                // Restore the depth recorded for the exact frame resumed.  A
                // nested ordinary handler restores the fault depth it was
                // entered at (the fault frame below stays counted), and a
                // fault frame restores its post-delivery depth (it can never
                // release itself, even with a rewritten fault marker).  The
                // arch context carries only the classic mask, so the realtime
                // half comes from the same kernel-owned record.
                rt_signal_mask restored_rt = 0;

                const bool tracked =
                    self->signal_frames().leave(restored_context, &restored_rt);

                self->signals().set_blocked(state.blocked);

                if (tracked)
                    self->signals().set_rt_blocked(restored_rt);

                self->clear_signal_restore_mask();
                self->signal_stack_on_alt(state.alt_stack);
            }

            return resumed;
        }
    };
} // namespace astia::proc::syscalls
