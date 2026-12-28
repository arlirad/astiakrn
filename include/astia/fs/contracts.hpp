#pragma once

#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/task.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/span.hpp>

namespace astia::fs {
    /// One kernel-visible buffer in an async vector operation.
    struct buffer {
        void* data   = nullptr;
        usz   length = 0;
    };

    /// One buffer of a scatter operation: unlike `buffer`, each entry
    /// carries its own device offset.
    struct buffer_at {
        void* data   = nullptr;
        usz   length = 0;
        u64   offset = 0;
    };

    /// Optional data-direction contracts.  A file that can be read derives
    /// from `readable`; one that can be written derives from `writable`.
    /// Callers query the contract through file::as_readable()/as_writable()
    /// instead of probing a virtual that returns -ENOSYS.
    class readable {
        public:
        virtual ~readable()                                               = default;
        virtual core::task<i64> readv(span<const buffer> buffers, u64 offset,
                                      core::cltoken token, bool nonblock) = 0;
    };

    class writable {
        public:
        virtual ~writable()                                                = default;
        virtual core::task<i64> writev(span<const buffer> buffers, u64 offset,
                                       core::cltoken token, bool nonblock) = 0;
    };

    class pollable {
        public:
        virtual ~pollable()                     = default;
        virtual u32 poll(u32 events, u32 flags) = 0;
    };

    class ioctlable {
        public:
        virtual ~ioctlable()                               = default;
        virtual core::task<i64> ioctl(u64 request, void* argp, usz size,
                                      core::cltoken token) = 0;
    };

    class mappable {
        public:
        virtual ~mappable() = default;

        /// The file's backing frames.  The returned region carries one
        /// object reference for the caller (retain_ref semantics),
        /// released with release_ref() once the mapping owns its own
        /// references.  nullptr when the object has no shareable frames.
        virtual mm::phys_region* memory_region() = 0;

        /// Resolve the backing region for a mapping at `file_offset`.  The
        /// returned region carries one object reference (retain_ref), or
        /// nullptr when no backing exists there.  `region_offset` receives
        /// the byte offset inside that region corresponding to `file_offset`
        /// and must be page-aligned; the default addresses a byte offset
        /// inside memory_region(), while object-addressed files (DRM fake
        /// mmap offsets) select a region and return offset zero within it.
        virtual mm::phys_region* mapping_at(u64 file_offset, u64& region_offset) {
            region_offset = file_offset;

            return memory_region();
        }

        virtual core::task<i64> sync_mapping(mm::phys_region* mapping, u64 offset,
                                             u64 length, u32 flags,
                                             core::cltoken token) = 0;
    };

    class truncatable {
        public:
        virtual ~truncatable()                                            = default;
        virtual core::task<i64> truncate(u64 length, core::cltoken token) = 0;

        /// Blocking bridge for the descriptor-level truncate_sync().  A
        /// storage backend overrides it when its async truncate needs the
        /// device pump the synchronous caller owns; the default keeps the
        /// one-shot await_now() behaviour used by in-memory contracts.
        virtual long truncate_sync(u64 length) {
            (void) length;

            return -ENOSYS;
        }

        /// Reserve backing space for [offset, offset + length) without
        /// changing the file size (mode 0).  Other modes report
        /// -EOPNOTSUPP until the backend learns them.
        virtual core::task<i64> fallocate(u64 offset, u64 length, u32 mode,
                                          core::cltoken token) {
            (void) offset;
            (void) length;
            (void) mode;
            (void) token;

            co_return -ENOSYS;
        }
    };

    class syncable {
        public:
        virtual ~syncable()                               = default;
        virtual core::task<i64> sync(core::cltoken token) = 0;
    };
} // namespace astia::fs
