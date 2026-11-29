#pragma once

#include <astia/arch/spinlock_guard.hpp>
#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/fs/file.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/mm/shweak.hpp>

namespace astia::io::aio {
    /// Deferred device readiness records.
    ///
    /// A record holds a weak handle to the file object rather than a raw
    /// pointer: the owner may close the descriptor (dropping the last shared
    /// reference) between readiness and the task-context service pass.  The
    /// handle is resolved under the same identity that created it, so a
    /// released target is dropped instead of dereferenced, and a retained
    /// reference protects the device for the duration of service_ready().
    class ready_list {
        public:
        static constexpr u32 capacity = 64;

        void note(const mm::shptr<fs::file>& device) {
            if (!device)
                return;

            arch::interrupt_spinlock_guard guard(_lock);

            for (u32 i = 0; i < _count; ++i) {
                const auto current = _entries[i].lock();

                if (current.get() == device.get())
                    return;
            }

            if (_count < capacity)
                _entries[_count++] = device.weak();
        }

        void service() {
            mm::shptr<fs::file> ready[capacity]{};

            u32 count = 0;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                count = _count;

                for (u32 i = 0; i < count; ++i) {
                    ready[i] = _entries[i].lock();

                    _entries[i] = {};
                }

                _count = 0;
            }

            for (u32 i = 0; i < count; ++i) {
                if (!ready[i])
                    continue;

                ready[i]->service_ready();

                if (!ready[i]->pending().empty())
                    note(ready[i]);
            }
        }

        /// Drop records whose target is gone or whose device queue drained.
        void prune() {
            mm::shptr<fs::file> current[capacity]{};

            u32 count = 0;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                count = _count;

                for (u32 i = 0; i < count; ++i) {
                    current[i] = _entries[i].lock();

                    _entries[i] = {};
                }

                _count = 0;
            }

            for (u32 i = 0; i < count; ++i) {
                if (current[i] && !current[i]->pending().empty())
                    note(current[i]);
            }
        }

        /// Drop the record for `device` without calling into it.
        void remove(const fs::file* device) {
            if (device == nullptr)
                return;

            arch::interrupt_spinlock_guard guard(_lock);

            u32 out = 0;

            for (u32 i = 0; i < _count; ++i) {
                const auto current = _entries[i].lock();

                if (current.get() == device) {
                    _entries[i] = {};

                    continue;
                }

                if (out != i)
                    _entries[out] = static_cast<mm::shweak<fs::file>&&>(_entries[i]);

                ++out;
            }

            for (u32 i = out; i < _count; ++i) {
                _entries[i] = {};
            }

            _count = out;
        }

        u32 size() const {
            arch::interrupt_spinlock_guard guard(_lock);

            return _count;
        }

        bool empty() const {
            return size() == 0;
        }

        private:
        mutable core::spinlock _lock;
        mm::shweak<fs::file>   _entries[capacity]{};
        u32                    _count = 0;
    };
} // namespace astia::io::aio
