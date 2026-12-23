#include <astia/api/errno.h>
#include <astia/api/signal.h>
#include <astia/api/syscalls.h>
#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/log.hpp>
#include <astia/memory.hpp>
#include <astia/mm/heap.hpp>
#include <astia/wait.hpp>

#include "../ipc/futex.hpp"
#include "../ipc/mapping.hpp"
#include "mapping.hpp"
#include "proc.hpp"
#include "scheduler.hpp"
#include "signal_info.hpp"
#include "syscall.hpp"
#include "user_mem.hpp"

namespace astia::arch {
    /// Port hook: the signal a non-memory U-mode exception should be
    /// reported as (SIGILL for an illegal instruction, SIGTRAP for a
    /// breakpoint), or an invalid signal to keep the generic SIGSEGV/SIGBUS.
    /// Weak: ports without a classification link no implementation.
    signal_number user_exception_signal(u64 error) __attribute__((weak));
} // namespace astia::arch

namespace astia::proc {
    static_assert(max_nested_fault_deliveries == ASTIA_MAX_NESTED_FAULTS,
                  "the published fault nesting bound must match the delivery policy");

    void apply_signal_state_transition(process& target, signal_number signal,
                                       signal_action action) {
        if (signal == signal_number::cont || is_uncatchable(signal) ||
            action == signal_action::default_action)
            target.signal_state_change(signal);
    }

    namespace {
        /// This module's log source: the same one proc.cpp logs under.
        using logs = astia::log::context<"proc">;

        void deliver_default_signal(arch::syscall_return& image, i64 result) {
            auto* owner = current_process();
            auto* self  = current_thread();

            if (owner == nullptr || self == nullptr)
                return;

            constexpr usz capacity = arch::max_signal_context_bytes;

            alignas(16) u8 storage[capacity]{};

            const usz saved_bytes = arch::signal_context_bytes();

            if (owner->process_exit_requested() && self->exit_requested()) {
                self->exit(reinterpret_cast<void*>(
                    static_cast<usz>(owner->requested_exit_status())));
                __builtin_unreachable();
            }

            signal_disposition disposition{};
            signal_info        info{};
            signal_number      signal = self->signals().take_unblocked(nullptr, &info);

            if (valid_signal(signal))
                disposition = owner->signals().disposition(signal);
            else
                signal = owner->signals().take_unblocked_for(self->signals().blocked(),
                                                             self->signals().rt_blocked(),
                                                             &disposition, &info);

            if (!valid_signal(signal))
                return;

            const bool suspended = self->has_signal_restore_mask();
            const u32  restore_mask =
                suspended ? self->signal_restore_mask() : self->signals().blocked();

            const rt_signal_mask restore_rt_mask =
                suspended ? self->signal_restore_rt_mask() : self->signals().rt_blocked();

            if (disposition.action == signal_action::handler) {
                const usz bytes =
                    saved_bytes + sizeof(astia_siginfo_t) + arch::signal_frame_reserve;
                const u64 stack = image.stack_pointer();

                if (stack < bytes || disposition.restorer == 0)
                    goto fatal_signal;

                const bool use_alt_stack = (disposition.flags & ASTIA_SA_ONSTACK) != 0 &&
                                           !self->signal_stack_on_alt() &&
                                           self->signal_stack_flags() != ASTIA_SS_DISABLE;
                u64 context = 0;

                if (use_alt_stack) {
                    const u64 top = self->signal_stack_sp() + self->signal_stack_size();

                    if (top < self->signal_stack_sp() || top < bytes)
                        goto fatal_signal;

                    context = (top - bytes) & ~u64{0xf};
                }
                else {
                    context = (stack - bytes) & ~u64{0xf};
                }

                const u64 info_address = context + saved_bytes;
                const u64 retaddr      = context - arch::signal_frame_reserve;

                if (!sys::user_span_ok(span<u8>::bytes(retaddr, bytes)) ||
                    !sys::user_code_ptr_ok(reinterpret_cast<u64>(disposition.handler)) ||
                    !sys::user_code_ptr_ok(reinterpret_cast<u64>(disposition.restorer)))
                    goto fatal_signal;

                const astia_siginfo_t user_info =
                    make_siginfo(info.signo, info.errno_value, info.code, info.pid,
                                 info.uid, info.status, info.addr, info.value);

                if (!sys::user_span_ok(
                        span<u8>::bytes(info_address, sizeof(user_info))) ||
                    !sys::copy_out(span<u8>::bytes(info_address, sizeof(user_info)),
                                   &user_info))
                    goto fatal_signal;

                if (saved_bytes > capacity)
                    goto fatal_signal;

                arch::capture_signal_context(storage, image, result, restore_mask,
                                             self->signal_stack_on_alt());

                // Pointer-width restorer slot (see the fault path below).
                if (!sys::copy_out(span<u8>::bytes(context, saved_bytes), storage) ||
                    !sys::copy_out(span<u8>::bytes(retaddr, sizeof(usz)),
                                   &disposition.restorer))
                    goto fatal_signal;

                if ((disposition.flags & ASTIA_SA_RESETHAND) != 0)
                    owner->signals().change_disposition(signal, {});

                const bool deferred = (disposition.flags & ASTIA_SA_NODEFER) == 0;

                const signal_mask    automatic_mask = deferred ? signal_bit(signal) : 0;
                const rt_signal_mask automatic_rt_mask =
                    deferred ? rt_signal_bit(signal) : 0;

                self->signals().block(automatic_mask | disposition.mask);
                self->signals().block_rt(automatic_rt_mask | disposition.rt_mask);
                // Ordinary delivery: the record restores the same depth on
                // sigreturn, so a return nested inside a fault handler never
                // releases the fault frame below it.
                self->signal_frames().enter(context, false, restore_rt_mask);
                // The context slot is always the saved context: the
                // restorer locates it from there even for a plain handler.
                image.enter_signal(
                    reinterpret_cast<u64>(disposition.handler), retaddr,
                    static_cast<u64>(signal),
                    (disposition.flags & ASTIA_SA_SIGINFO) != 0 ? info_address : 0,
                    context, disposition.restorer);

                if (use_alt_stack)
                    self->signal_stack_on_alt(true);

                return;
            }

            if (default_action(signal) == signal_default::terminate ||
                default_action(signal) == signal_default::core) {
                owner->terminate_for_signal(signal, self);
                self->exit(reinterpret_cast<void*>(
                    static_cast<usz>(wait_signal_exit_status(static_cast<u8>(signal)))));
                __builtin_unreachable();
            }

            if (default_action(signal) == signal_default::stop ||
                default_action(signal) == signal_default::continue_) {
                // Stop/continue transitions are applied synchronously by
                // kill/terminal group delivery.  Consuming the pending bit
                // here must not requeue SIGTSTP forever (or turn SIGCONT
                // into an ordinary ignored signal).
                if (suspended) {
                    self->signals().set_blocked(restore_mask);
                    self->signals().set_rt_blocked(restore_rt_mask);
                    self->clear_signal_restore_mask();
                }

                return;
            }

            // A default-ignored signal is consumed here.  Re-queueing it
            // would make every syscall exit deliver SIGCHLD forever when a
            // shell has no explicit SIGCHLD disposition.
            if (default_action(signal) == signal_default::ignore) {
                if (suspended) {
                    self->signals().set_blocked(restore_mask);
                    self->signals().set_rt_blocked(restore_rt_mask);
                    self->clear_signal_restore_mask();
                }

                return;
            }

            owner->signals().send(signal);

            return;
        fatal_signal:
            owner->terminate_for_signal(signal, self);
            self->exit(reinterpret_cast<void*>(
                static_cast<usz>(wait_signal_exit_status(static_cast<u8>(signal)))));
            __builtin_unreachable();
        }

        /* spawnve's three arguments cross as user pointers: a path
         * string and two NULL-terminated pointer vectors, each element
         * of a vector another string.  Everything lands in one kernel
         * block before proc::spawnve sees it.  The subsequent image load is
         * asynchronous, so the syscall may yield while the file is read;
         * unlike waitpid it never waits for the child to exit.  Bounds: 256
         * B per string, 32 elements per vector; past that the vectors are
         * rejected with -E2BIG rather than walked forever. */

        /// mmap — private memory in the caller's address space:
        /// anonymous, or a snapshot of an open file.  `addr` is a
        /// placement hint, never a forced address.  Never blocks.

        /// munmap — remove [addr, addr + len) from the caller's
        /// address space.  Never blocks.

        /// fork — duplicate the caller copy-on-write.  The one handler
        /// that takes the trap image itself instead of its six argument
        /// registers: the child resumes at the caller's own ring-3
        /// instruction, so proc::fork wants the caller's whole register
        /// state.  Never blocks.

        /// The #PF path's repair offer for ring-3 faults: the process
        /// resolves its copy-on-write pages (fork's shared mappings);
        /// everything it declines stays fatal.
        bool user_fault(u64 addr, bool write) {
            auto* owner = current_process();

            return owner != nullptr && owner->cow_fault(addr, write);
        }

        bool user_fault_signal(arch::interrupt_frame* raw_frame, u64 addr, u64 error) {
            auto* owner = current_process();
            auto* self  = current_thread();

            if (owner == nullptr || self == nullptr || raw_frame == nullptr)
                return false;

            // A fault in the range past the mapped object's end is a SIGBUS
            // (POSIX), not the SIGSEGV every other unresolvable fault gets.
            // A port may classify non-memory exceptions further (SIGILL,
            // SIGTRAP).
            signal_number signal =
                owner->fault_is_bus(addr) ? signal_number::bus : signal_number::segv;

            if (astia::arch::user_exception_signal != nullptr) {
                const signal_number classified =
                    astia::arch::user_exception_signal(error);

                if (valid_signal(classified))
                    signal = classified;
            }

            const auto fatal_signal = [&]() -> bool {
                owner->terminate_for_signal(signal, self);
                self->request_kill();
                return true;
            };
            const auto disposition = owner->signals().disposition(signal);

            // A fault cannot stay pending until its signal is unblocked, so
            // a blocked fault takes the default action.  In particular the
            // automatic mask blocks SIGSEGV while its own handler runs: a
            // handler that faults again dies here instead of recursing.
            // SA_NODEFER skips that block, so the active fault frame count
            // bounds the re-entry instead.
            if (fault_takes_default_action(disposition, self->signals().blocked(), signal,
                                           self->signal_frames().fault_depth()))
                return fatal_signal();

            constexpr usz capacity    = arch::max_signal_context_bytes;
            const usz     saved_bytes = arch::signal_context_bytes();

            if (saved_bytes == 0 || saved_bytes > capacity)
                return fatal_signal();

            alignas(16) u8 storage[capacity]{};

            const usz bytes =
                saved_bytes + sizeof(astia_siginfo_t) + arch::signal_frame_reserve;
            const u64 stack = arch::interrupt_stack_pointer(raw_frame);

            if (stack < bytes || disposition.restorer == 0)
                return fatal_signal();

            const bool use_alt_stack = (disposition.flags & ASTIA_SA_ONSTACK) != 0 &&
                                       !self->signal_stack_on_alt() &&
                                       self->signal_stack_flags() != ASTIA_SS_DISABLE;
            u64 context = 0;

            if (use_alt_stack) {
                const u64 top = self->signal_stack_sp() + self->signal_stack_size();

                if (top < self->signal_stack_sp() || top < bytes)
                    return fatal_signal();

                context = (top - bytes) & ~u64{0xf};
            }
            else {
                context = (stack - bytes) & ~u64{0xf};
            }

            const u64 info_address = context + saved_bytes;
            const u64 retaddr      = context - arch::signal_frame_reserve;

            if (!sys::user_span_ok(span<u8>::bytes(retaddr, bytes)) ||
                !sys::user_code_ptr_ok(reinterpret_cast<u64>(disposition.handler)) ||
                !sys::user_code_ptr_ok(reinterpret_cast<u64>(disposition.restorer)))
                return fatal_signal();

            const i32 code = (error & 1) != 0 ? ASTIA_SEGV_ACCERR : ASTIA_SEGV_MAPERR;

            const astia_siginfo_t user_info =
                make_siginfo(static_cast<i32>(signal), 0, code, 0, 0, 0, addr);

            if (!sys::user_span_ok(span<u8>::bytes(info_address, sizeof(user_info))) ||
                !sys::copy_out(span<u8>::bytes(info_address, sizeof(user_info)),
                               &user_info))
                return fatal_signal();

            arch::capture_fault_signal_context(storage, *raw_frame,
                                               self->signals().blocked(),
                                               self->signal_stack_on_alt());

            // The restorer slot is pointer-width: copying sizeof(u64) here
            // would write the upper half of a 32-bit pointer into the first
            // argument slot on ILP32.
            if (!sys::copy_out(span<u8>::bytes(context, saved_bytes), storage) ||
                !sys::copy_out(span<u8>::bytes(retaddr, sizeof(usz)),
                               &disposition.restorer))
                return fatal_signal();

            if ((disposition.flags & ASTIA_SA_RESETHAND) != 0)
                owner->signals().change_disposition(signal, {});

            const bool deferred = (disposition.flags & ASTIA_SA_NODEFER) == 0;

            const signal_mask    automatic_mask    = deferred ? signal_bit(signal) : 0;
            const rt_signal_mask automatic_rt_mask = deferred ? rt_signal_bit(signal) : 0;
            // The arch context carries the classic mask; the realtime half is
            // restored from this kernel-owned record, so capture it before
            // the handler's mask is installed.
            const rt_signal_mask restore_rt_mask = self->signals().rt_blocked();

            self->signals().block(automatic_mask | disposition.mask);
            self->signals().block_rt(automatic_rt_mask | disposition.rt_mask);
            // Fault-delivered: the record keeps this frame's depth (after the
            // increment), so resuming it through sigreturn cannot undo it.
            self->signal_frames().enter(context, true, restore_rt_mask);
            // The context slot is always the saved context: the restorer
            // locates it from there even for a plain handler.
            arch::interrupt_enter_signal(
                raw_frame, reinterpret_cast<u64>(disposition.handler), retaddr,
                static_cast<u64>(signal),
                (disposition.flags & ASTIA_SA_SIGINFO) != 0 ? info_address : 0, context,
                disposition.restorer);

            if (use_alt_stack)
                self->signal_stack_on_alt(true);

            return true;
        }
    }

    bool register_proc_hooks() {
        return sys::register_exit_hook(deliver_default_signal) &&
               arch::register_user_fault_handler(user_fault) &&
               arch::register_user_fault_signal_handler(user_fault_signal);
    }
} // namespace astia::proc
