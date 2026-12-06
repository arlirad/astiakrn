#include "locks.hpp"

#include <astia/api/errno.h>
#include <astia/core/spinlock.hpp>

namespace astia::fs::locks {
    namespace {
        constexpr usz capacity  = 256;
        constexpr u64 unbounded = ~u64{0};

        struct record {
            bool used   = false;
            u32  device = 0;
            u64  inode  = 0;
            u32  pid    = 0;
            i32  type   = type_unlock;
            u64  start  = 0;
            u64  end    = 0;
        };

        record         records[capacity];
        core::spinlock table_lock;

        u64 range_end(u64 start, u64 length) {
            if (length == 0)
                return unbounded;

            const u64 end = start + length;

            return end < start ? unbounded : end;
        }

        bool same_file(const record& entry, u32 device, u64 inode) {
            return entry.device == device && entry.inode == inode;
        }

        bool overlaps(const record& entry, u64 start, u64 end) {
            return entry.start < end && start < entry.end;
        }

        bool conflicts(const record& entry, i32 type) {
            return entry.type == type_write || type == type_write;
        }

        record* allocate() {
            for (usz index = 0; index < capacity; ++index) {
                if (!records[index].used)
                    return &records[index];
            }

            return nullptr;
        }

        /// Remove or split `pid`'s records overlapping [start, end).
        bool trim(u32 device, u64 inode, u32 pid, u64 start, u64 end) {
            for (usz index = 0; index < capacity; ++index) {
                record& entry = records[index];

                if (!entry.used || !same_file(entry, device, inode) || entry.pid != pid ||
                    !overlaps(entry, start, end))
                    continue;

                if (entry.start < start && entry.end > end) {
                    // The new lock sits inside an existing one: keep both
                    // sides as separate records.
                    record* tail = allocate();
                    if (tail == nullptr)
                        return false;

                    *tail       = entry;
                    tail->start = end;

                    entry.end = start;

                    continue;
                }

                if (entry.start < start) {
                    entry.end = start;

                    continue;
                }

                if (entry.end > end) {
                    entry.start = end;

                    continue;
                }

                entry.used = false;
            }

            return true;
        }

        void merge(u32 device, u64 inode, u32 pid, i32 type) {
            for (usz first = 0; first < capacity; ++first) {
                record& left = records[first];

                if (!left.used || !same_file(left, device, inode) || left.pid != pid ||
                    left.type != type)
                    continue;

                for (usz second = first + 1; second < capacity; ++second) {
                    record& right = records[second];

                    if (!right.used || !same_file(right, device, inode) ||
                        right.pid != pid || right.type != type)
                        continue;

                    if (left.end < right.start || right.end < left.start)
                        continue;

                    if (right.start < left.start)
                        left.start = right.start;

                    if (right.end > left.end)
                        left.end = right.end;

                    right.used = false;
                }
            }
        }
    } // namespace

    long set(u32 device, u64 inode, u32 pid, i32 type, u64 start, u64 length) {
        if (type != type_read && type != type_write && type != type_unlock)
            return -EINVAL;

        const u64 end = range_end(start, length);

        if (start >= end)
            return -EINVAL;

        core::spinlock_guard guard(table_lock);

        if (type == type_unlock) {
            if (!trim(device, inode, pid, start, end))
                return -ENOLCK;

            return 0;
        }

        for (const record& entry : records) {
            if (!entry.used || !same_file(entry, device, inode) || entry.pid == pid)
                continue;

            if (overlaps(entry, start, end) && conflicts(entry, type))
                return -EAGAIN;
        }

        if (!trim(device, inode, pid, start, end))
            return -ENOLCK;

        record* slot = allocate();
        if (slot == nullptr)
            return -ENOLCK;

        *slot = record{};

        slot->used   = true;
        slot->device = device;
        slot->inode  = inode;
        slot->pid    = pid;
        slot->type   = type;
        slot->start  = start;
        slot->end    = end;

        merge(device, inode, pid, type);

        return 0;
    }

    long get(u32 device, u64 inode, u32 pid, i32 type, u64 start, u64 length,
             conflict& out) {
        if (type != type_read && type != type_write)
            return -EINVAL;

        const u64 end = range_end(start, length);

        if (start >= end)
            return -EINVAL;

        out = conflict{};

        core::spinlock_guard guard(table_lock);

        for (const record& entry : records) {
            if (!entry.used || !same_file(entry, device, inode) || entry.pid == pid)
                continue;

            if (!overlaps(entry, start, end) || !conflicts(entry, type))
                continue;

            out.type   = entry.type;
            out.start  = entry.start;
            out.length = entry.end == unbounded ? 0 : entry.end - entry.start;
            out.pid    = entry.pid;

            break;
        }

        return 0;
    }

    void release_file(u32 device, u64 inode, u32 pid) {
        core::spinlock_guard guard(table_lock);

        for (record& entry : records) {
            if (entry.used && same_file(entry, device, inode) && entry.pid == pid)
                entry.used = false;
        }
    }

    void release_process(u32 pid) {
        core::spinlock_guard guard(table_lock);

        for (record& entry : records) {
            if (entry.used && entry.pid == pid)
                entry.used = false;
        }
    }
} // namespace astia::fs::locks
