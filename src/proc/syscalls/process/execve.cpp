#include <astia/api/errno.h>
#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/fs.hpp>
#include <astia/mapping.hpp>

#include "../../proc.hpp"
#include "argv.hpp"
#include "exec/permission.hpp"
#include "path_staging.hpp"
#include "syscall.hpp"
#include "user_mem.hpp"

namespace astia::proc::syscalls {
    struct execve : sys::syscall_handler<execve, sys::syscall_id::execve,
                                         sys::syscall_mode::async> {
        static core::task<i64> invoke(sys::syscall_trap        trap,
                                      sys::user_ptr<char>      path_ptr,
                                      sys::user_ptr<const u64> argv_ptr,
                                      sys::user_ptr<const u64> envp_ptr) {
            detail::path_staging path{path_ptr};

            const i64 staged = path.copy();
            if (staged != 0)
                co_return staged;

            detail::argument_staging staging;

            if (!staging.allocate())
                co_return -ENOMEM;

            const i64 copied = staging.copy(argv_ptr.address(), envp_ptr.address());
            if (copied != 0)
                co_return copied;

            auto* owner = current_process();
            auto* self  = current_thread();

            if (owner == nullptr || self == nullptr)
                co_return -ESRCH;

            char resolved[fs::path_max]{};

            auto resolved_result = co_await owner->resolve_path(
                path.c_str(), span<char>(resolved, sizeof resolved), true);

            const i64 resolve_rc =
                resolved_result ? resolved_result.value
                                : static_cast<i64>(error_errno(resolved_result.error));
            if (resolve_rc < 0)
                co_return resolve_rc;

            auto permission =
                co_await astia::exec::exec_path_check_async(*owner, resolved);

            const i64 permission_rc =
                permission ? permission.value
                           : static_cast<i64>(error_errno(permission.error));
            if (permission_rc < 0)
                co_return permission_rc;

            auto opened = co_await fs::open_path(resolved);

            if (!opened || !opened.value)
                co_return -ENOENT;

            auto file = opened.value;

            const long size = file->size();
            if (size <= 0)
                co_return -ENOEXEC;

            auto owner_ref = retain_process(owner->pid());
            auto self_ref  = owner->retain_thread(self);

            if (!owner_ref || !self_ref)
                co_return -ESRCH;

            auto result = co_await owner_ref->exec_user_file_async(
                static_cast<mm::shptr<fs::open_file>&&>(file), static_cast<usz>(size),
                resolved, staging.argv(), staging.envp());
            if (!result)
                co_return -errno_value(result.error);

            {
                arch::interrupt_guard gate;

                const u64 stack_bytes = owner_ref->stack_mapping_bytes();

                self_ref->user_stack_top(result.value.stack);
                self_ref->user_stack_metadata(user_stack_top - stack_bytes, stack_bytes);
                arch::context_set_fs_base(self_ref->context(), owner_ref->tls_tcb());
                // The resume image is set before the fs-base hook runs: on
                // SPARC64 that hook enters ring 3 through the user-entry
                // trampoline and never returns, because an async door can
                // resume in an arbitrary window and the ta return path cannot
                // rebuild the ring from there (astiakrn#1114).
                trap.image.set_resume_point(result.value.entry, result.value.stack,
                                            arch::user_resume_flags());

                arch::context* const entry_context = self_ref->context();

                // The hook below never returns on SPARC64, so the references
                // the abandoned stack would have destroyed are dropped here.
                // The coroutine frame and the path/staging buffers still leak
                // once per exec: accepted until a scheduler-based entry
                // replaces this.
                self_ref  = decltype(self_ref)();
                owner_ref = decltype(owner_ref)();

                // The activation stays inside the gate: the staged thread
                // pointer lives in switched context state, so a preemption
                // between the two calls would overwrite it with the resumed
                // kernel's register and install a bogus TLS pointer.
                arch::context_activate_fs_base(entry_context, trap.image);
            }

            co_return 0;
        }
    };
} // namespace astia::proc::syscalls
