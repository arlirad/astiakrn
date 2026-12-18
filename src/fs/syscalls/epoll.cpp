#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/fs/contracts.hpp>
#include <astia/fs/open_file.hpp>
#include <astia/fs/types.hpp>
#include <astia/mm/share.hpp>
#include <astia/span.hpp>

#include "../../proc/mapping.hpp"
#include "../../proc/proc.hpp"
#include "../../proc/process.hpp"
#include "../../proc/scheduler.hpp"
#include "../../proc/thread.hpp"
#include "../../sys/user_mem.hpp"

#include <syscall.hpp>

namespace astia::fs {
    namespace {
        constexpr u32 epoll_max_watches  = 64;
        constexpr u32 epoll_waiter_slots = 32;

        struct epoll_watch {
            fd_t                 fd = fd_t{-1};
            mm::shptr<open_file> handle;
            u32                  events     = 0;
            u32                  last_ready = 0;
            u64                  data       = 0;
            bool                 disabled   = false;
            bool                 used       = false;
        };

        struct waiter_registration {
            u32 slot   = epoll_waiter_slots;
            u64 ticket = 0;

            bool valid() const {
                return ticket != 0 && slot < epoll_waiter_slots;
            }
        };

        struct waiter_wake {
            waiter_registration     registration;
            mm::shptr<proc::thread> value;
        };

        struct waiter_entry {
            mm::shptr<proc::thread> value;
            u64                     ticket       = 0;
            u64                     deadline     = 0;
            bool                    timed        = false;
            bool                    expired      = false;
            bool                    wake_pending = false;
        };

        class waiter_registry {
            public:
            bool add(const mm::shptr<proc::thread>& value, bool timed, u64 deadline) {
                if (!value)
                    return false;

                for (u32 index = 0; index < epoll_waiter_slots; ++index) {
                    if (_entries[index].value &&
                        _entries[index].value.get() == value.get())
                        return true;
                }

                for (u32 index = 0; index < epoll_waiter_slots; ++index) {
                    waiter_entry& entry = _entries[index];

                    if (entry.value)
                        continue;

                    entry.value        = value;
                    entry.ticket       = ++_next_ticket;
                    entry.deadline     = deadline;
                    entry.timed        = timed;
                    entry.expired      = false;
                    entry.wake_pending = false;

                    return true;
                }

                return false;
            }

            u32 remove(proc::thread* value, mm::shptr<proc::thread>* output,
                       u32 capacity) {
                if (value == nullptr || output == nullptr)
                    return 0;

                u32 count = 0;

                for (u32 index = 0; index < epoll_waiter_slots; ++index) {
                    waiter_entry& entry = _entries[index];

                    if (!entry.value || entry.value.get() != value)
                        continue;

                    if (count == capacity)
                        break;

                    output[count++] = static_cast<mm::shptr<proc::thread>&&>(entry.value);
                    entry           = {};
                }

                return count;
            }

            bool consume_wake(proc::thread* value) {
                for (u32 index = 0; index < epoll_waiter_slots; ++index) {
                    waiter_entry& entry = _entries[index];

                    if (!entry.value || entry.value.get() != value)
                        continue;

                    const bool pending = entry.wake_pending;

                    entry.wake_pending = false;

                    return pending;
                }

                return false;
            }

            bool timed_out(proc::thread* value) const {
                for (u32 index = 0; index < epoll_waiter_slots; ++index) {
                    const waiter_entry& entry = _entries[index];

                    if (entry.value && entry.value.get() == value)
                        return entry.expired;
                }

                return false;
            }

            u32 wake(waiter_wake* output, u32 capacity) {
                if (output == nullptr)
                    return 0;

                u32 count = 0;

                for (u32 index = 0; index < epoll_waiter_slots && count < capacity;
                     ++index) {
                    waiter_entry& entry = _entries[index];

                    if (!entry.value)
                        continue;

                    entry.wake_pending         = true;
                    output[count].registration = {index, entry.ticket};
                    output[count].value        = entry.value;

                    ++count;
                }

                return count;
            }

            u32 expire(u64 now_ticks, waiter_wake* output, u32 capacity) {
                if (output == nullptr)
                    return 0;

                u32 count = 0;

                for (u32 index = 0; index < epoll_waiter_slots && count < capacity;
                     ++index) {
                    waiter_entry& entry = _entries[index];

                    if (!entry.value || !entry.timed || entry.expired ||
                        entry.deadline > now_ticks)
                        continue;

                    entry.expired              = true;
                    entry.wake_pending         = true;
                    output[count].registration = {index, entry.ticket};
                    output[count].value        = entry.value;

                    ++count;
                }

                return count;
            }

            bool registration_current(const waiter_registration& registration,
                                      const proc::thread*        value) const {
                if (!registration.valid() || value == nullptr)
                    return false;

                const waiter_entry& entry = _entries[registration.slot];

                return entry.value && entry.value.get() == value &&
                       entry.ticket == registration.ticket;
            }

            private:
            waiter_entry _entries[epoll_waiter_slots]{};
            u64          _next_ticket = 0;
        };

        core::spinlock g_waiter_lock;

        waiter_registry& epoll_waiters() {
            static waiter_registry value;

            return value;
        }

        astia::atomic<u32> g_active_waits{0};

        /// The readiness and tick hooks run for every device event and every
        /// timer tick; with no epoll wait in flight they must stay a single
        /// atomic load, not a lock and a stack array.
        struct active_wait_guard {
            active_wait_guard() {
                g_active_waits.fetch_add(1, astia::memory_order::acq_rel);
            }

            ~active_wait_guard() {
                g_active_waits.fetch_sub(1, astia::memory_order::acq_rel);
            }
        };
    } // namespace

    class epoll_file final : public file, public pollable {
        public:
        static constexpr u32 max_watches = epoll_max_watches;

        optional<pollable&> as_pollable() override {
            return *this;
        }

        const char* device_name() const override {
            return "epoll";
        }

        file_mode mode() const override {
            return file_mode(file_type::character, default_character_device_permissions);
        }

        u32 poll(u32 events, u32 flags) override {
            (void) flags;

            arch::interrupt_spinlock_guard guard(_lock);

            for (u32 index = 0; index < epoll_max_watches; ++index) {
                const epoll_watch& watch = _watches[index];

                if (!watch.used || watch.disabled || !watch.handle)
                    continue;

                if (watch.handle->poll(watch.events) != 0)
                    return POLLIN & events;
            }

            return 0;
        }

        long ctl(i32 operation, i32 fd, const astia_epoll_event& event,
                 proc::process& owner) {
            if (fd < 0)
                return -EBADF;

            auto handle = owner.descriptor(fd_t{fd});
            if (!handle)
                return -EBADF;

            arch::interrupt_spinlock_guard guard(_lock);

            epoll_watch* entry = find(fd);

            switch (operation) {
            case ASTIA_EPOLL_CTL_ADD:
                if (entry != nullptr)
                    return -EEXIST;

                entry = find_free();
                if (entry == nullptr)
                    return -ENOSPC;

                entry->fd         = fd_t{fd};
                entry->handle     = handle;
                entry->events     = event.events;
                entry->data       = event.data;
                entry->last_ready = 0;
                entry->disabled   = false;
                entry->used       = true;

                return 0;
            case ASTIA_EPOLL_CTL_MOD:
                if (entry == nullptr)
                    return -ENOENT;

                entry->handle     = handle;
                entry->events     = event.events;
                entry->data       = event.data;
                entry->last_ready = 0;
                entry->disabled   = false;

                return 0;
            case ASTIA_EPOLL_CTL_DEL:
                if (entry == nullptr)
                    return -ENOENT;

                *entry = {};

                return 0;
            default:
                return -EINVAL;
            }
        }

        /// Level-triggered scan; edge watches only report new readiness bits
        /// and re-arm once the descriptor goes quiet.  Undelivered watches
        /// keep their edge state so a short event array does not lose them.
        u32 scan(astia_epoll_event* output, u32 capacity) {
            arch::interrupt_spinlock_guard guard(_lock);

            u32 delivered = 0;

            for (u32 index = 0; index < epoll_max_watches; ++index) {
                epoll_watch& watch = _watches[index];

                if (!watch.used || watch.disabled || !watch.handle)
                    continue;

                const u32 revents =
                    watch.handle->poll(watch.events | ASTIA_EPOLLERR | ASTIA_EPOLLHUP);
                if (revents == 0) {
                    watch.last_ready = 0;

                    continue;
                }

                if ((watch.events & ASTIA_EPOLLET) != 0 &&
                    (revents & ~watch.last_ready) == 0)
                    continue;

                if (delivered >= capacity)
                    continue;

                watch.last_ready = revents;

                output[delivered].events =
                    revents & (watch.events | ASTIA_EPOLLERR | ASTIA_EPOLLHUP);
                output[delivered].data = watch.data;

                ++delivered;

                if ((watch.events & ASTIA_EPOLLONESHOT) != 0) {
                    watch.disabled   = true;
                    watch.last_ready = 0;
                }
            }

            return delivered;
        }

        private:
        epoll_watch* find(i32 fd) {
            for (u32 index = 0; index < epoll_max_watches; ++index) {
                if (_watches[index].used && _watches[index].fd.value == fd)
                    return &_watches[index];
            }

            return nullptr;
        }

        epoll_watch* find_free() {
            for (u32 index = 0; index < epoll_max_watches; ++index) {
                if (!_watches[index].used)
                    return &_watches[index];
            }

            return nullptr;
        }

        core::spinlock _lock;
        epoll_watch    _watches[epoll_max_watches]{};
    };

    namespace {
        void deliver_wake(const waiter_wake& entry) {
            bool current;

            {
                arch::interrupt_spinlock_guard guard(g_waiter_lock);

                current = epoll_waiters().registration_current(entry.registration,
                                                               entry.value.get());
            }

            if (!current)
                return;

            proc::thread* waiter = entry.value.get();

            if (waiter->state() != proc::thread_state::blocked)
                return;

            if (waiter->wake_wait())
                (void) proc::scheduler::wake(waiter);
        }

        void wake_waiters() {
            waiter_wake entries[epoll_waiter_slots];

            u32 count;

            {
                arch::interrupt_spinlock_guard guard(g_waiter_lock);

                count = epoll_waiters().wake(entries, epoll_waiter_slots);
            }

            for (u32 index = 0; index < count; ++index) {
                deliver_wake(entries[index]);
            }
        }

        bool add_waiter(proc::process& owner, proc::thread& self, bool timed,
                        u64 deadline) {
            auto retained = owner.retain_thread(&self);
            if (!retained)
                return false;

            arch::interrupt_spinlock_guard guard(g_waiter_lock);

            return epoll_waiters().add(retained, timed, deadline);
        }

        void remove_waiter(proc::thread& self) {
            mm::shptr<proc::thread> removed[epoll_waiter_slots];

            {
                arch::interrupt_spinlock_guard guard(g_waiter_lock);

                (void) epoll_waiters().remove(&self, removed, epoll_waiter_slots);
            }
        }

        bool waiter_expired(proc::thread& self) {
            arch::interrupt_spinlock_guard guard(g_waiter_lock);

            return epoll_waiters().timed_out(&self);
        }

        class epoll_park {
            public:
            epoll_park(proc::thread& self, arch::interrupt_guard& gate)
                : _self(self), _gate(gate) {}

            bool await_ready() const noexcept {
                return false;
            }

            bool await_suspend(std::coroutine_handle<> continuation) {
                bool parked;

                {
                    arch::interrupt_spinlock_guard guard(g_waiter_lock);

                    parked = !epoll_waiters().consume_wake(&_self);

                    if (parked)
                        parked = _self.arm_park_unless_cancelled(continuation);
                }

                _gate.unlock();

                return parked;
            }

            void await_resume() const noexcept {}

            private:
            proc::thread&          _self;
            arch::interrupt_guard& _gate;
        };
    } // namespace
} // namespace astia::fs

extern "C" void astia_readiness_notify() {
    if (astia::fs::g_active_waits.load(astia::memory_order::acquire) == 0)
        return;

    astia::fs::wake_waiters();
}

extern "C" void astia_epoll_expire_waiters(astia::u64 now_ticks) {
    if (astia::fs::g_active_waits.load(astia::memory_order::acquire) == 0)
        return;

    astia::fs::waiter_wake entries[astia::fs::epoll_waiter_slots];
    astia::u32             count;

    {
        astia::arch::interrupt_spinlock_guard guard(astia::fs::g_waiter_lock);

        count = astia::fs::epoll_waiters().expire(now_ticks, entries,
                                                  astia::fs::epoll_waiter_slots);
    }

    for (astia::u32 index = 0; index < count; ++index) {
        astia::fs::deliver_wake(entries[index]);
    }
}

namespace astia::fs::syscalls {
    namespace {
        epoll_file* epoll_of(const mm::shptr<open_file>& handle) {
            if (!handle || !handle->parent())
                return nullptr;

            const char* name = handle->parent()->device_name();

            if (name == nullptr || name[0] != 'e' || name[1] != 'p' || name[2] != 'o' ||
                name[3] != 'l' || name[4] != 'l' || name[5] != '\0')
                return nullptr;

            return static_cast<epoll_file*>(handle->parent().get());
        }

        u64 timeout_ticks(i64 milliseconds) {
            const u64 hz = arch::timer_hz();

            if (hz == 0 || milliseconds <= 0)
                return 0;

            const u64 value = static_cast<u64>(milliseconds);

            return (value / 1000) * hz + ((value % 1000) * hz + 999) / 1000;
        }
    } // namespace

    struct epoll_create1
        : sys::syscall_handler<epoll_create1, sys::syscall_id::epoll_create1,
                               sys::syscall_mode::sync> {
        static i64 invoke(i64 raw_flags) {
            const u32 flags = static_cast<u32>(raw_flags);

            if ((flags & ~static_cast<u32>(ASTIA_EPOLL_CLOEXEC)) != 0)
                return -EINVAL;

            auto* owner = proc::current_process();
            if (owner == nullptr)
                return -ESRCH;

            auto instance = mm::share<epoll_file>();
            if (!instance)
                return -ENOMEM;

            const u32 status = static_cast<u32>(ASTIA_AIO_O_RDWR);

            auto handle = mm::share<open_file>(
                instance, static_cast<open_file_status_flags>(status));

            if (!handle)
                return -ENOMEM;

            const u32 descriptor_flags = (flags & ASTIA_EPOLL_CLOEXEC) != 0
                                             ? static_cast<u32>(ASTIA_FD_CLOEXEC)
                                             : 0u;

            const auto installed = owner->allocate_descriptor(handle, descriptor_flags);

            return installed ? installed.value.value : -EMFILE;
        }
    };

    struct epoll_ctl : sys::syscall_handler<epoll_ctl, sys::syscall_id::epoll_ctl,
                                            sys::syscall_mode::sync> {
        static i64 invoke(i64 raw_epfd, i64 raw_operation, i64 raw_fd,
                          sys::user_ptr<astia_epoll_event> event) {
            auto* owner = proc::current_process();
            if (owner == nullptr)
                return -ESRCH;

            auto        handle   = owner->descriptor(fd_t{static_cast<i32>(raw_epfd)});
            epoll_file* instance = epoll_of(handle);

            if (instance == nullptr)
                return -EBADF;

            if (raw_fd < 0 || raw_fd > 0x7fffffff)
                return -EBADF;

            if (raw_fd == raw_epfd)
                return -EINVAL;

            astia_epoll_event value{};

            if (raw_operation != ASTIA_EPOLL_CTL_DEL) {
                const auto range = event.validate();

                if (!range || !sys::copy_in(&value, range.value.bytes()))
                    return -EFAULT;
            }

            return instance->ctl(static_cast<i32>(raw_operation),
                                 static_cast<i32>(raw_fd), value, *owner);
        }
    };

    struct epoll_wait : sys::syscall_handler<epoll_wait, sys::syscall_id::epoll_wait,
                                             sys::syscall_mode::async> {
        static core::task<i64> invoke(i64                              raw_epfd,
                                      sys::user_ptr<astia_epoll_event> events,
                                      i64 raw_maxevents, i64 raw_timeout) {
            auto* owner = proc::current_process();
            auto* self  = proc::current_thread();

            if (owner == nullptr || self == nullptr)
                co_return -ESRCH;

            const active_wait_guard active;

            if (raw_maxevents <= 0)
                co_return -EINVAL;

            u32 maxevents = static_cast<u32>(raw_maxevents);

            if (maxevents > epoll_file::max_watches)
                maxevents = epoll_file::max_watches;

            auto        handle   = owner->descriptor(fd_t{static_cast<i32>(raw_epfd)});
            epoll_file* instance = epoll_of(handle);

            if (instance == nullptr)
                co_return -EBADF;

            const auto range = events.validate(maxevents);
            if (!range)
                co_return -EFAULT;

            const bool infinite = raw_timeout < 0;
            const u64  ticks    = infinite ? 0 : timeout_ticks(raw_timeout);
            const u64  deadline = infinite ? 0 : arch::timer_ticks() + ticks;

            astia_epoll_event local[epoll_file::max_watches];

            while (true) {
                if (!add_waiter(*owner, *self, !infinite, deadline))
                    co_return -EAGAIN;

                const u32 count = instance->scan(local, maxevents);
                if (count != 0) {
                    remove_waiter(*self);

                    if (!sys::copy_out(range.value.bytes(count), local))
                        co_return -EFAULT;

                    co_return static_cast<i64>(count);
                }

                if (raw_timeout == 0 || waiter_expired(*self)) {
                    remove_waiter(*self);

                    co_return 0;
                }

                if (self->cancellation_pending()) {
                    remove_waiter(*self);

                    co_return -EINTR;
                }

                arch::interrupt_guard gate;

                co_await epoll_park{*self, gate};

                remove_waiter(*self);

                if (self->cancellation_pending())
                    co_return -EINTR;
            }
        }
    };

    struct epoll_pwait : sys::syscall_handler<epoll_pwait, sys::syscall_id::epoll_pwait,
                                              sys::syscall_mode::async> {
        static core::task<i64> invoke(i64                              raw_epfd,
                                      sys::user_ptr<astia_epoll_event> events,
                                      i64 raw_maxevents, i64 raw_timeout,
                                      [[maybe_unused]] sys::user_ptr<u32> sigmask) {
            const auto completed =
                co_await epoll_wait::invoke(raw_epfd, events, raw_maxevents, raw_timeout);

            co_return completed ? completed.value : -errno_value(completed.error);
        }
    };
} // namespace astia::fs::syscalls
