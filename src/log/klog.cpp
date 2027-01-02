#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/log/klog.hpp>

extern "C" void astia_klog_notify() __attribute__((weak));

namespace astia::log {
    namespace {
        char           ring[klog_capacity];
        u64            ring_start = 0; // absolute offset of ring[0] when full
        u64            ring_end   = 0; // absolute offset after the newest byte
        core::spinlock ring_lock;
    } // namespace

    void klog_append(const char* data, u32 length, bool notify) {
        if (data == nullptr || length == 0)
            return;

        {
            arch::interrupt_guard gate;
            core::spinlock_guard  guard(ring_lock);

            for (u32 index = 0; index < length; ++index) {
                if (ring_end - ring_start >= klog_capacity)
                    ++ring_start;

                ring[ring_end % klog_capacity] = data[index];

                ++ring_end;
            }
        }

        if (notify && astia_klog_notify != nullptr)
            astia_klog_notify();
    }

    u64 klog_oldest_offset() {
        arch::interrupt_guard gate;
        core::spinlock_guard  guard(ring_lock);

        return ring_start;
    }

    u64 klog_end_offset() {
        arch::interrupt_guard gate;
        core::spinlock_guard  guard(ring_lock);

        return ring_end;
    }

    long klog_read(u64 offset, void* buffer, u32 length) {
        if (buffer == nullptr && length != 0)
            return -EFAULT;

        if (length == 0)
            return 0;

        arch::interrupt_guard gate;
        core::spinlock_guard  guard(ring_lock);

        if (offset < ring_start)
            offset = ring_start;

        if (offset >= ring_end)
            return 0;

        const u64 available = ring_end - offset;
        const u32 count     = available < length ? static_cast<u32>(available) : length;

        auto* out = static_cast<u8*>(buffer);

        for (u32 index = 0; index < count; ++index) {
            out[index] = static_cast<u8>(ring[(offset + index) % klog_capacity]);
        }

        return static_cast<long>(count);
    }
} // namespace astia::log
