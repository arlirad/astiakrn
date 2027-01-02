#include "proc.hpp"

#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/api/termios.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/platform.hpp>
#include <astia/atomic.hpp>
#include <astia/mm/address_space.hpp>
#include <astia/mm/share.hpp>
#include <astia/rcu/tree.hpp>

#include "../sys/aio.hpp"
#include "../sys/user_mem.hpp"
#include "events.hpp"
#include "limits.hpp"
#include "scheduler.hpp"
#include "signal_permission.hpp"
#include "terminal_name.hpp"

#include <new>

extern "C" {
astia::u32 astia_proc_init_stage = 0;
}

namespace astia::proc {
    namespace {
        process* kernel = nullptr;
        thread*  current[arch::platform::max_cpu_count]{};
        // These counters are deliberately raw: the public IDs remain domain
        // types, while the atomic operation can advance the underlying ABI
        // value without taking the process registry lock.  Unsigned fetch-add
        // wraps exactly as the old increment did.
        u32 next_tid = 1;
        u32 next_pid = 1;

        using process_registry = rcu::tree<u32, mm::shptr<process>>;

        // The tree is non-trivial, so it is placement-constructed in init().
        // The kernel never destroys it.
        alignas(process_registry) u8 registry_storage[sizeof(process_registry)];
        process_registry* registry = nullptr;

        bool is_valid_process_pointer(const process* value) {
            if (value == nullptr)
                return false;

            const u64 address = reinterpret_cast<u64>(value);

            // Debug guard: a garbage pointer is 0/1/misaligned; a stale but
            // valid one still passes, but this catches the wild cases.
            if ((address & (alignof(process) - 1)) != 0)
                return false;

            const mm::address_space map = mm::address_space::kernel();

            if (map.valid() && map.translate(address) == mm::address_space::invalid)
                return false;

            return true;
        }

        bool is_live(const process* value) {
            return is_valid_process_pointer(value) &&
                   value->state() != process_state::zombie &&
                   value->state() != process_state::dead;
        }

        /// A zombie keeps its process group until it is reaped, as on Linux
        /// and the BSDs.  A shell's pipeline relies on this: the first
        /// command may exit before the later ones join its group and make
        /// it the terminal's foreground group.
        bool is_group_member(const process* value) {
            return is_valid_process_pointer(value) &&
                   value->state() != process_state::dead;
        }

        /// Detach a leaving child from its parent's wait list.  The parent
        /// may already be gone, in which case there is nothing to remove.
        void detach_from_parent(process* value) {
            if (value == nullptr || value->parent_pid() == value->pid())
                return;

            if (auto parent = retain_process(value->parent_pid()))
                parent->remove_child(value->pid());
        }

        bool take_registered(pid_t id, mm::shptr<process>& taken) {
            if (registry == nullptr)
                return false;

            if (!registry->remove(raw_id(id), taken))
                return false;

            detach_from_parent(taken.get());

            return true;
        }

        pgrp_t process_group_for(pid_t id) {
            return pgrp_from_raw(raw_id(id));
        }

        bool is_process_group_leader(const process* value) {
            return value != nullptr &&
                   value->process_group() == process_group_for(value->pid());
        }
    }

    bool register_process(const mm::shptr<process>& value) {
        if (!value || registry == nullptr)
            return false;

        const u64 limit = value->child_process_limit();

        if (!registry->insert_if(raw_id(value->pid()), 0, value, [&] {
                const u64 configured = process_admission_limit();
                const u64 effective  = limit < configured ? limit : configured;

                return registry->size() < effective;
            }))
            return false;

        // The wait list is the only way waitpid finds this child; a child that
        // cannot be listed must not be published.
        if (value->parent_pid() != value->pid()) {
            if (auto parent = retain_process(value->parent_pid())) {
                if (!parent->add_child(value)) {
                    mm::shptr<process> removed;

                    (void) registry->remove(raw_id(value->pid()), removed);

                    return false;
                }
            }
        }

        return true;
    }

    bool unregister_process(process* value) {
        if (value == nullptr || registry == nullptr)
            return false;

        mm::shptr<process> removed;

        if (!registry->remove(raw_id(value->pid()), removed))
            return false;

        if (removed)
            detach_from_parent(removed.get());

        return static_cast<bool>(removed);
    }

    pid_t allocate_pid() {
        return pid_from_raw(
            astia::atomic_ref<u32>(next_pid).fetch_add(1u, memory_order::relaxed));
    }

    bool init() {
        if (kernel != nullptr) {
            astia_proc_init_stage = 1;

            return false;
        }

        registry = ::new (registry_storage) process_registry;

        auto kernel_ref = mm::share<process>(pid_t{}, pid_t{}, "kernel");
        if (!kernel_ref) {
            astia_proc_init_stage = 2;

            return false;
        }

        kernel = kernel_ref.get();

        if (!registry->insert(0, 0, kernel_ref) || !kernel->install_standard_streams()) {
            astia_proc_init_stage = 3;

            mm::shptr<process> removed;

            (void) registry->remove(0, removed);

            kernel = nullptr;

            return false;
        }

        auto bootstrap = mm::share<thread>(kernel, allocate_tid());

        if (!bootstrap || !kernel->add_thread(bootstrap)) {
            astia_proc_init_stage = 4;

            mm::shptr<process> removed;

            (void) registry->remove(0, removed);

            kernel = nullptr;

            return false;
        }

        bootstrap->state(thread_state::running);

        current[arch::cpu::current_index()] = bootstrap.get();

        kernel->state(process_state::runnable);

        return true;
    }

    process* kernel_process() {
        return kernel;
    }

    process* current_process() {
        thread* value = current_thread();

        return value == nullptr ? nullptr : value->owner();
    }

    thread* current_thread() {
        return current_thread_on(arch::cpu::current_index());
    }

    thread* current_thread_on(u32 cpu_index) {
        return cpu_index < arch::platform::max_cpu_count ? current[cpu_index] : nullptr;
    }

    bool current_cpu_usage(cpu_usage& usage) {
        process* self = current_process();
        if (self == nullptr)
            return false;

        usage = self->cpu_accounting();

        return true;
    }

    void terminate_current_if_killed() {
        auto* self = current_thread();

        if (self == nullptr || self->owner() == nullptr)
            return;

        auto* owner = self->owner();

        if (self->kill_pending()) {
            const signal_number signal = owner->termination_signal() == signal_number{}
                                             ? signal_number::kill
                                             : owner->termination_signal();

            owner->signal_termination(signal);
            self->exit(reinterpret_cast<void*>(
                static_cast<usz>(wait_signal_exit_status(static_cast<u8>(signal)))));
            __builtin_unreachable();
        }

        if (owner->process_exit_requested() && self->exit_requested()) {
            self->exit(reinterpret_cast<void*>(
                static_cast<usz>(owner->requested_exit_status())));
            __builtin_unreachable();
        }

        signal_number signal = self->signals().pending_fatal_default_for(
            self->signals().blocked(), self->signals().rt_blocked());

        if (!valid_signal(signal))
            signal = owner->signals().pending_fatal_default_for(
                self->signals().blocked(), self->signals().rt_blocked());

        if (!valid_signal(signal))
            return;

        owner->terminate_for_signal(signal, self);
        self->exit(reinterpret_cast<void*>(
            static_cast<usz>(wait_signal_exit_status(static_cast<u8>(signal)))));
        __builtin_unreachable();
    }

    tid_t allocate_tid() {
        return astia::atomic_ref<u32>(next_tid).fetch_add(1u, memory_order::relaxed);
    }

    void set_current_thread(thread* value) {
        const u32 index = arch::cpu::current_index();

        if (index < arch::platform::max_cpu_count)
            current[index] = value;
    }

    void expire_alarms() {
        if (registry == nullptr)
            return;

        const u64 now = arch::timer_ticks();

        registry->for_each([now](u32, u32, const mm::shptr<process>& value) {
            if (is_live(value.get()))
                value->expire_alarm(now);
        });
    }

    void expire_signal_waiters() {
        if (registry == nullptr)
            return;

        const u64 hz = arch::timer_hz();
        if (hz == 0)
            return;

        const u64 now          = arch::timer_ticks();
        const u64 monotonic_ns = (now / hz) * nanoseconds_per_second +
                                 (now % hz) * nanoseconds_per_second / hz;

        registry->for_each([monotonic_ns](u32, u32, const mm::shptr<process>& value) {
            if (is_live(value.get()))
                value->expire_signal_waiters(monotonic_ns);
        });
    }

    core::task<mm::shptr<process>> spawnve(process* parent, mm::shptr<fs::open_file> file,
                                           usz length, char* const argv[],
                                           char* const envp[]) {
        if (parent == nullptr || !file || length == 0)
            co_return error_t::einval;

        auto child = mm::share<process>(allocate_pid(), parent->pid(), file->path());
        if (!child)
            co_return error_t::enomem;

        child->inherit_groups(*parent);
        child->state(process_state::runnable);

        if (!child->copy_descriptors_from(*parent))
            co_return error_t::enomem;

        child->close_on_exec_descriptors();

        u64 entry = 0;

        auto loaded = co_await child->load_user_file_async(*parent, file, length, &entry);

        if (!loaded || !loaded.value)
            co_return loaded.error == error_t::enone ? error_t::einval : loaded.error;

        if (!register_process(child))
            co_return error_t::eagain;

        if (!child->create_user_thread(entry, argv, envp)) {
            (void) unregister_process(child.get());
            parent->wake_waiters();

            co_return error_t::eagain;
        }

        co_return static_cast<mm::shptr<process>&&>(child);
    }

    mm::shptr<process> find_process(pid_t id) {
        if (registry == nullptr)
            return {};

        auto found = registry->retain(raw_id(id));

        return found ? static_cast<mm::shptr<process>&&>(found.value)
                     : mm::shptr<process>{};
    }

    mm::shptr<process> retain_process(pid_t id) {
        if (registry == nullptr)
            return {};

        auto found = registry->retain(raw_id(id));

        return found ? static_cast<mm::shptr<process>&&>(found.value)
                     : mm::shptr<process>{};
    }

    i64 process_snapshot(u64 output, u32 capacity) {
        if (capacity > ASTIA_PROCESS_SNAPSHOT_MAX || (capacity != 0 && output == 0))
            return -EINVAL;

        astia_process_info records[ASTIA_PROCESS_SNAPSHOT_MAX]{};

        u32 count = 0;

        if (registry != nullptr) {
            registry->for_each([&](u32, u32, const mm::shptr<process>& entry) {
                if (count >= capacity)
                    return;

                process* value = entry.get();

                auto& record = records[count++];

                record.pid   = static_cast<i32>(raw_id(value->pid()));
                record.ppid  = static_cast<i32>(raw_id(value->parent_pid()));
                record.state = static_cast<u32>(value->state());

                process::metadata_snapshot metadata{};

                value->snapshot_metadata(metadata);

                record.pgid     = static_cast<i32>(raw_id(metadata.process_group));
                record.uid      = metadata.uid;
                record.gid      = metadata.gid;
                record.has_ctty = metadata.controlling_terminal ? 1u : 0u;

                if (metadata.controlling_terminal &&
                    !terminal_name(*metadata.controlling_terminal, record.ctty,
                                   sizeof record.ctty)) {
                    // A terminal without a VFS path is reported as unknown
                    // rather than as an empty name.
                    record.ctty[0] = '?';
                    record.ctty[1] = '\0';
                }

                const char* name = value->name();

                for (u32 n = 0; name != nullptr && n + 1 < sizeof(record.name) && name[n];
                     ++n) {
                    record.name[n] = name[n];
                }
            });
        }

        const auto destination =
            sys::user_ptr<astia_process_info>(output).validate(count);

        if (count != 0 &&
            (!destination || !sys::copy_out(destination.value.bytes(count), records)))
            return -EFAULT;

        return count;
    }

    pgrp_t getpgrp() {
        process* owner = current_process();

        return owner == nullptr ? pgrp_t{} : owner->process_group();
    }

    i64 getpgid(pid_t target) {
        process* owner = current_process();
        if (owner == nullptr)
            return -ESRCH;

        if (target == pid_t{})
            return static_cast<i64>(raw_id(owner->process_group()));

        mm::shptr<process> selected = retain_process(target);
        if (!selected)
            return -ESRCH;

        return static_cast<i64>(raw_id(selected->process_group()));
    }

    i64 getsid(pid_t target) {
        process* owner = current_process();
        if (owner == nullptr)
            return -ESRCH;

        if (target == pid_t{})
            return static_cast<i64>(raw_id(owner->session()));

        mm::shptr<process> selected = retain_process(target);
        if (!selected)
            return -ESRCH;

        return static_cast<i64>(raw_id(selected->session()));
    }

    i64 acquire_controlling_terminal(const mm::shptr<fs::open_file>& terminal) {
        process* owner = current_process();

        if (owner == nullptr || !terminal)
            return -ENXIO;

        if (!owner->claim_controlling_terminal(terminal))
            return -EPERM;

        i32        group = static_cast<i32>(raw_id(owner->process_group()));
        const long rc    = terminal->acquire_controlling_terminal(group);
        if (rc < 0) {
            owner->controlling_terminal({});

            return rc;
        }

        return 0;
    }

    mm::shptr<fs::open_file> controlling_terminal() {
        process* owner = current_process();

        return owner == nullptr ? mm::shptr<fs::open_file>{}
                                : owner->controlling_terminal();
    }

    bool has_controlling_terminal() {
        return static_cast<bool>(controlling_terminal());
    }

    bool process_group_exists(pgrp_t group, pid_t session) {
        if (registry == nullptr)
            return false;

        bool found = false;

        registry->for_each([&](u32, u32, const mm::shptr<process>& entry) {
            process* value = entry.get();

            if (is_group_member(value) && value->process_group() == group &&
                value->session() == session)
                found = true;
        });

        return found;
    }

    i64 terminal_signal_foreground(pgrp_t foreground, signal_number signal) {
        if (foreground == pgrp_t{})
            return -ESRCH;

        return signal_process_group(foreground, signal);
    }

    namespace {
        /// Resolve the request's submitter to the process whose credentials
        /// the access check must judge.  A request with no submitter (a
        /// synchronous read outside the async seam, or a kernel callback)
        /// falls back to the caller.  A named submitter that is not the
        /// caller is revalidated through the registry — `pid` names the
        /// process without dereferencing a pointer that may outlive it — so
        /// the returned reference stays alive for the check.
        process* resolve_submitter(const io::submitter& submitter,
                                   mm::shptr<process>& retained, bool& expired) {
            expired = false;

            if (submitter.process == nullptr)
                return current_process();

            if (submitter.process == current_process())
                return submitter.process;

            retained = retain_process(submitter.pid);

            if (!retained || retained.get() != submitter.process) {
                expired = true;

                return nullptr;
            }

            return submitter.process;
        }

        terminal_access_result terminal_background_access(process*      owner,
                                                          pgrp_t        foreground,
                                                          signal_number signal) {
            if (owner == nullptr || foreground == pgrp_t{} ||
                owner->process_group() == foreground)
                return terminal_access_result::allowed;

            const signal_mask bit = signal_bit(signal);
            // When the owner is not the running process its own mask decides
            // whether the signal can be delivered; the mask of whichever
            // thread services the parked operation is unrelated.
            auto* self = owner == current_process() ? current_thread() : nullptr;
            const signal_mask blocked =
                self == nullptr ? owner->signals().blocked() : self->signals().blocked();

            if ((blocked & bit) != 0 ||
                owner->signals().disposition(signal).action == signal_action::ignore)
                return terminal_access_result::io_error;

            if (signal_process_group(owner->process_group(), signal) < 0)
                return terminal_access_result::io_error;

            return owner->signals().disposition(signal).action == signal_action::handler
                       ? terminal_access_result::interrupted
                       : terminal_access_result::retry;
        }
    } // namespace

    terminal_access_result terminal_read_allowed(const io::submitter& submitter,
                                                 pgrp_t               foreground) {
        mm::shptr<process> retained;

        bool expired = false;

        process* owner = resolve_submitter(submitter, retained, expired);

        if (expired)
            return terminal_access_result::io_error;

        return terminal_background_access(owner, foreground, signal_number::ttin);
    }

    terminal_access_result terminal_write_allowed(const io::submitter& submitter,
                                                  pgrp_t foreground, bool tostop) {
        mm::shptr<process> retained;

        bool expired = false;

        process* owner = resolve_submitter(submitter, retained, expired);

        if (expired)
            return terminal_access_result::io_error;

        if (owner == nullptr || foreground == pgrp_t{} ||
            owner->process_group() == foreground || !tostop)
            return terminal_access_result::allowed;

        return terminal_background_access(owner, foreground, signal_number::ttou);
    }

    terminal_access_result terminal_set_foreground_allowed(pgrp_t foreground,
                                                           pgrp_t requested) {
        process* owner = current_process();
        if (owner == nullptr)
            return terminal_access_result::denied;

        if (!process_group_exists(requested, owner->session()))
            return terminal_access_result::denied;

        if (foreground == pgrp_t{} || owner->process_group() == foreground)
            return terminal_access_result::allowed;

        const signal_mask bit  = signal_bit(signal_number::ttou);
        auto*             self = current_thread();
        const signal_mask blocked =
            self != nullptr ? self->signals().blocked() : owner->signals().blocked();

        if ((blocked & bit) != 0 ||
            owner->signals().disposition(signal_number::ttou).action ==
                signal_action::ignore)
            return terminal_access_result::allowed;

        return terminal_background_access(owner, foreground, signal_number::ttou);
    }

    i64 setpgid(pid_t pid, pgrp_t pgid) {
        process* caller = current_process();
        if (caller == nullptr)
            return -ESRCH;

        const bool self_target = pid == pid_t{};
        if (self_target)
            pid = caller->pid();

        if (pgid == pgrp_t{})
            pgid = pgrp_from_raw(raw_id(pid));

        if (pid == pid_t{} || pgid == pgrp_t{})
            return -EINVAL;

        mm::shptr<process> selected;

        // pid==0 is explicitly the caller, so use that stable object directly.
        process* target = caller;

        if (!self_target) {
            selected = retain_process(pid);
            target   = selected.get();
        }

        if (!is_live(target))
            return -ESRCH;

        if (target != caller && target->parent_pid() != caller->pid())
            return -ESRCH;

        if (target->session() != caller->session())
            return -EPERM;

        // POSIX keeps the parent out of a child's process-group state once
        // that child has exec'd: the new image may manage its own job control.
        if (target != caller && target->execed())
            return -EACCES;

        // POSIX rejects setpgid() for a session leader, including a
        // redundant request for its current process group.
        if (is_process_group_leader(target) && target->session() == target->pid())
            return -EPERM;

        if (pgid != pgrp_from_raw(raw_id(target->pid())) &&
            !process_group_exists(pgid, caller->session()))
            return -EPERM;

        target->process_group(pgid);

        return 0;
    }

    i64 setsid() {
        process* owner = current_process();
        if (owner == nullptr)
            return -ESRCH;

        if (is_process_group_leader(owner))
            return -EPERM;

        owner->session(owner->pid());
        owner->process_group(process_group_for(owner->pid()));
        owner->controlling_terminal({});

        return static_cast<i64>(raw_id(owner->session()));
    }

    namespace {
        bool deliver_signal(process* target, signal_number value,
                            const signal_info& info) {
            if (!target->signals().send(value, info))
                return false;

            target->interrupt_signal_io(value);

            if (value == signal_number::kill) {
                target->signal_termination(signal_number::kill);
                target->request_kill();
            }
            else {
                apply_signal_state_transition(
                    *target, value, target->signals().disposition(value).action);
            }

            if (target->signals().has_unblocked_interrupting())
                sys::io_interrupt_process(target, -EINTR);

            target->wake_signal_waiters();

            return true;
        }

        i64 audience_error(signal_audience_status status) {
            switch (status) {
            case signal_audience_status::none:
                return -ESRCH;
            case signal_audience_status::denied:
                return -EPERM;
            case signal_audience_status::allowed:
                return 0;
            }

            return -ESRCH;
        }
    } // namespace

    i64 signal_process_group(pgrp_t group, signal_number value, signal_info info,
                             const signal_sender* sender) {
        if (!valid_signal(value) && value != signal_number{})
            return -EINVAL;

        if (registry == nullptr)
            return -ESRCH;

        u32  count           = 0;
        bool delivery_failed = false;

        signal_number failed_signal{};

        signal_audience audience;

        registry->for_each([&](u32, u32, const mm::shptr<process>& entry) {
            process* target = entry.get();

            if (!is_live(target) || target->process_group() != group)
                return;

            if (sender != nullptr &&
                !audience.admit(sender->uid, sender->euid, target->uid(), target->euid()))
                return;

            ++count;

            if (value != signal_number{} && !delivery_failed &&
                !deliver_signal(target, value, info)) {
                delivery_failed = true;
                failed_signal   = value;
            }
        });

        if (delivery_failed)
            return is_rt_signal(failed_signal) ? -EAGAIN : -EINVAL;

        if (sender != nullptr)
            return audience_error(audience.status());

        return count != 0 ? 0 : -ESRCH;
    }

    i64 signal_all_processes(signal_number value, signal_info info,
                             const signal_sender& sender, pid_t exclude) {
        if (!valid_signal(value) && value != signal_number{})
            return -EINVAL;

        if (registry == nullptr)
            return -ESRCH;

        bool delivery_failed = false;

        signal_number failed_signal{};

        signal_audience audience;

        registry->for_each([&](u32, u32, const mm::shptr<process>& entry) {
            process* target = entry.get();

            if (!signal_all_target_eligible(is_live(target), target->pid(), exclude))
                return;

            if (!audience.admit(sender.uid, sender.euid, target->uid(), target->euid()))
                return;

            if (value != signal_number{} && !delivery_failed &&
                !deliver_signal(target, value, info)) {
                delivery_failed = true;
                failed_signal   = value;
            }
        });

        if (delivery_failed)
            return is_rt_signal(failed_signal) ? -EAGAIN : -EINVAL;

        return audience_error(audience.status());
    }

    i64 signal_process(pid_t target_pid, signal_number value, signal_info info,
                       const signal_sender* sender) {
        auto target = retain_process(target_pid);
        if (!target)
            return -ESRCH;

        if (sender != nullptr &&
            !signal_permission(sender->uid, sender->euid, target->uid(), target->euid()))
            return -EPERM;

        if (value == signal_number{})
            return 0;

        if (!valid_signal(value))
            return -EINVAL;

        if (!deliver_signal(target.get(), value, info))
            return is_rt_signal(value) ? -EAGAIN : -EINVAL;

        return 0;
    }

    namespace {
        /// Suspends a waitpid scan until a child changes state.  The caller
        /// masks interrupts so registration and the scan stay atomic against
        /// child exit; the awaiter arms the continuation and unmasks them
        /// only once the thread is parked.
        struct child_wait {
            thread& self;

            bool await_ready() const {
                return false;
            }

            bool await_suspend(std::coroutine_handle<> continuation) {
                if (!self.arm_park_unless_cancelled(continuation)) {
                    arch::cpu::interrupts();

                    return false;
                }

                arch::cpu::interrupts();

                return true;
            }

            void await_resume() {}
        };
    } // namespace

    core::task<i64> waitpid(i32 pid, i32* status, wait_options options) {
        process* parent = current_process();
        thread*  self   = current_thread();

        if (parent == nullptr || self == nullptr)
            co_return -ESRCH;

        const bool group_wait = pid < -1;

        const pgrp_t requested_group =
            group_wait ? wait_group_from_selector(pid)
                       : (pid == 0 ? parent->process_group() : pgrp_t{});

        if (raw_wait_options(options) & ~valid_wait_option_bits)
            co_return -EINVAL;

        i64 result = 0;

        while (true) {
            // From here to the suspension the scan and the waiter
            // registration must be atomic against child exits, which can
            // only happen by running the child on this single CPU.
            arch::cpu::nointerrupts();
            self->state(thread_state::blocked);

            if (!parent->add_waiter(self)) {
                // Never block without a slot: child exit would have no way
                // to wake this thread, leaving waitpid stuck forever.
                self->state(thread_state::running);

                result = -EAGAIN;

                break;
            }

            bool has_children = false;
            bool zombie_found = false;

            mm::shptr<process> taken;

            pid_t zombie_pid{};

            parent->for_each_child([&](const mm::shptr<process>& entry) {
                process* child = entry.get();
                if (child == nullptr)
                    return;

                if (pid > 0 && child->pid() != wait_pid_from_selector(pid))
                    return;

                if ((group_wait || pid == 0) && child->process_group() != requested_group)
                    return;

                has_children = true;

                if (result != 0 || zombie_found)
                    return;

                if (child->state() == process_state::zombie) {
                    zombie_found = true;
                    zombie_pid   = child->pid();

                    return;
                }

                if (has_wait_option(options, wait_options::untraced) &&
                    child->stop_event_pending()) {
                    if (status != nullptr)
                        *status = child->stop_status();

                    child->clear_stop_event();

                    result = static_cast<i64>(raw_id(child->pid()));

                    return;
                }

                if (has_wait_option(options, wait_options::continued) &&
                    child->continued_event_pending()) {
                    if (status != nullptr)
                        *status = wait_continued_marker;

                    child->clear_continued_event();

                    result = static_cast<i64>(raw_id(child->pid()));
                }
            });

            if (zombie_found) {
                // Membership is removed under the admin lock, but the moved
                // reference keeps the process alive until this scope drops it.
                if (!take_registered(zombie_pid, taken)) {
                    self->state(thread_state::running);
                    arch::cpu::interrupts();
                    continue;
                }

                // `taken` now owns the registry's reference; dropping it
                // below runs ~process, which frees the address space
                // and the dead threads' kernel stacks.  The child was
                // already switched off this CPU before we were resumed.
                const pid_t child_pid = taken->pid();

                if (status != nullptr)
                    *status = taken->wait_status();

                result = static_cast<i64>(raw_id(child_pid));

                parent->remove_waiter(self);
                self->state(thread_state::running);

                taken = {};

                break;
            }

            if (result != 0) {
                parent->remove_waiter(self);
                self->state(thread_state::running);
                break;
            }

            if (!has_children) {
                parent->remove_waiter(self);
                self->state(thread_state::running);

                result = -ECHILD;

                break;
            }

            if (has_wait_option(options, wait_options::nohang)) {
                parent->remove_waiter(self);
                self->state(thread_state::running);

                result = 0;

                break;
            }

            const signal_mask    blocked    = self->signals().blocked();
            const rt_signal_mask rt_blocked = self->signals().rt_blocked();

            if (self->cancellation_pending() ||
                self->signals().has_unblocked_eintr_for(blocked, rt_blocked) ||
                parent->signals().has_unblocked_eintr_for(blocked, rt_blocked)) {
                parent->remove_waiter(self);
                self->state(thread_state::running);

                result = -EINTR;

                break;
            }

            // A live child exists: park until thread_exited() wakes us.
            // The wake clears our waiter slot, so it is re-added at the
            // top of the next scan.
            co_await child_wait{*self};
        }

        arch::cpu::interrupts();

        co_return result;
    }
} // namespace astia::proc
