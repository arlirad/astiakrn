#pragma once

#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/fs/open_file.hpp>
#include <astia/fs/types.hpp>
#include <astia/mm/shptr.hpp>

// The epoll watch table: per-watch bookkeeping and the level-triggered scan
// used by the ctl/poll/wait paths.  Kept apart from the syscall plumbing so
// the scan - which must attribute readiness to the watch that has it, never
// to a position - is host-testable.
namespace astia::fs {
    struct epoll_watch {
        fd_t                 fd = fd_t{-1};
        mm::shptr<open_file> handle;
        u32                  events     = 0;
        u32                  last_ready = 0;
        u64                  data       = 0;
        bool                 disabled   = false;
        bool                 used       = false;
    };

    class epoll_watch_table {
        public:
        static constexpr u32 max_watches = 64;

        long add(i32 fd, const mm::shptr<open_file>& handle, u32 events, u64 data) {
            arch::interrupt_spinlock_guard guard(_lock);

            if (find(fd) != nullptr)
                return -EEXIST;

            epoll_watch* entry = find_free();
            if (entry == nullptr)
                return -ENOSPC;

            entry->fd         = fd_t{fd};
            entry->handle     = handle;
            entry->events     = events;
            entry->data       = data;
            entry->last_ready = 0;
            entry->disabled   = false;
            entry->used       = true;

            return 0;
        }

        long mod(i32 fd, const mm::shptr<open_file>& handle, u32 events, u64 data) {
            arch::interrupt_spinlock_guard guard(_lock);

            epoll_watch* entry = find(fd);
            if (entry == nullptr)
                return -ENOENT;

            entry->handle     = handle;
            entry->events     = events;
            entry->data       = data;
            entry->last_ready = 0;
            entry->disabled   = false;

            return 0;
        }

        long remove(i32 fd) {
            arch::interrupt_spinlock_guard guard(_lock);

            epoll_watch* entry = find(fd);
            if (entry == nullptr)
                return -ENOENT;

            *entry = {};

            return 0;
        }

        u32 poll(u32 events) {
            arch::interrupt_spinlock_guard guard(_lock);

            for (u32 index = 0; index < max_watches; ++index) {
                const epoll_watch& watch = _watches[index];

                if (!watch.used || watch.disabled || !watch.handle)
                    continue;

                if (watch.handle->poll(watch.events) != 0)
                    return POLLIN & events;
            }

            return 0;
        }

        /// Level-triggered scan; edge watches only report new readiness bits
        /// and re-arm once the descriptor goes quiet.  Undelivered watches
        /// keep their edge state so a short event array does not lose them.
        u32 scan(astia_epoll_event* output, u32 capacity) {
            arch::interrupt_spinlock_guard guard(_lock);

            u32 delivered = 0;

            for (u32 index = 0; index < max_watches; ++index) {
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
            for (u32 index = 0; index < max_watches; ++index) {
                if (_watches[index].used && _watches[index].fd.value == fd)
                    return &_watches[index];
            }

            return nullptr;
        }

        epoll_watch* find_free() {
            for (u32 index = 0; index < max_watches; ++index) {
                if (!_watches[index].used)
                    return &_watches[index];
            }

            return nullptr;
        }

        core::spinlock _lock;
        epoll_watch    _watches[max_watches]{};
    };
} // namespace astia::fs
