#pragma once

#include <astia/common.hpp>

namespace astia::log {
    /// Bytes retained by the kernel log ring buffer exposed through /dev/klog.
    inline constexpr u32 klog_capacity = 64u * 1024u;

    /// Append one complete formatted record to the kernel log ring.  Called
    /// by the log writer with the record lock held; records are stored in
    /// order and the oldest bytes are overwritten once the ring is full.
    /// `notify` wakes poll/epoll followers; panic records skip it.
    void klog_append(const char* data, u32 length, bool notify = true);

    /// Copy up to `length` bytes beginning at absolute log offset `offset`
    /// into `buffer`.  Returns the number of bytes copied (zero at the end
    /// of the retained log), or a negative errno.  An offset older than the
    /// retained ring is advanced to the oldest byte still available.
    long klog_read(u64 offset, void* buffer, u32 length);

    /// Absolute offset of the oldest byte currently retained in the ring.
    u64 klog_oldest_offset();

    /// Absolute offset immediately after the newest byte in the ring.  This
    /// advances with every append even while the ring overwrites old bytes.
    u64 klog_end_offset();
} // namespace astia::log
