#pragma once

#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/optional.hpp>
#include <astia/span.hpp>

namespace astia::sysvars {
    /// Longest accepted tunable path, including the terminator.
    inline constexpr usz path_capacity = 128;

    /// Largest string a tunable cell holds, terminator included.  The ABI
    /// bound and the payload bound are deliberately the same number.
    inline constexpr u32 string_capacity_max = 256;

    enum class kind : u8 {
        u32,
        u64,
        boolean,
        string,
    };

    /// Immutable string payload.  Every published value is a fresh object
    /// that is never modified afterwards, so a snapshot can be read without
    /// any lock.
    struct text {
        u32  length = 0;
        char bytes[string_capacity_max]{};
    };

    using text_ptr = mm::shptr<text>;

    /// Mutable string tunable storage.  A reader takes a retained snapshot
    /// under one short spinlock and then reads the immutable text without
    /// blocking; a writer publishes a new text and the previous one lives
    /// until the last snapshot releases it - the same lifetime rule as the
    /// rest of the kernel's RCU structures, carried by the refcount.
    class string {
        public:
        string() = default;

        string(const string&)            = delete;
        string& operator=(const string&) = delete;

        /// Retained snapshot of the current text; empty before the first
        /// write or after a failed one.
        text_ptr read() const {
            core::spinlock_guard guard(_lock);

            return _value;
        }

        /// Publish `value` (copied, terminator appended).  Fails when the
        /// text does not fit string_capacity_max or allocation fails; the
        /// previous value stays published on failure.
        bool write(span<const char> value);

        bool write(const char* value);

        /// Bytes the current text occupies on the ABI, terminator included.
        u32 value_size() const;

        /// Copy the current text into `out`, terminator included, and report
        /// its length.  Fails when `out` is too small.
        bool load(span<char> out, usz& length) const;

        private:
        mutable core::spinlock _lock;
        text_ptr               _value;
    };

    /// One registered tunable as published by find().  The registry owns the
    /// descriptor but never the storage: the registrant keeps the variable
    /// (or cell) alive for as long as the entry may be looked up.
    ///
    /// Scalar storage is an astia::atomic<T>: owners read it with a plain
    /// load, and the registry and the sysctl writer use the same atomic API,
    /// so a value is never torn.  String storage is a string.
    struct leaf {
        char  path[path_capacity]{};
        void* storage = nullptr;
        u64   hash    = 0;
        u32   uid     = 0;
        u32   gid     = 0;
        kind  type    = kind::u32;
        u16   mode    = 0;
    };

    /// Register a tunable.  `path` is a dotted name ("proc.hostname"), unique
    /// across the registry; `mode` uses the usual permission bits and `uid`/
    /// `gid` own it for the sysctl permission check.
    ///
    /// Registration fails for a null or empty path, a path at least
    /// path_capacity long, a taken path, or allocation failure.  The storage
    /// must outlive the registration.
    bool register_u32(const char* path, atomic<u32>* value, u16 mode = 0644, u32 uid = 0,
                      u32 gid = 0);
    bool register_u64(const char* path, atomic<u64>* value, u16 mode = 0644, u32 uid = 0,
                      u32 gid = 0);
    bool register_bool(const char* path, atomic<bool>* value, u16 mode = 0644,
                       u32 uid = 0, u32 gid = 0);
    bool register_string(const char* path, string* cell, u16 mode = 0644, u32 uid = 0,
                         u32 gid = 0);

    /// Look up a tunable by exact path.  Lock-free; the returned descriptor is
    /// a snapshot and its storage pointer stays valid while the registrant
    /// lives.  Unknown paths and hash collisions both report empty.
    optional<leaf> find(const char* path);

    /// Number of registered tunables.
    u32 count();

    /// A lock-free range over immutable snapshots of registered tunables.
    /// Iterators copy their current page, so dereferenced entries remain valid
    /// until the iterator is advanced or destroyed.
    class range {
        private:
        static constexpr u32 page_capacity = 16;

        public:
        class iterator {
            public:
            const leaf& operator*() const;
            iterator&   operator++();

            bool operator==(const iterator& other) const;
            bool operator!=(const iterator& other) const {
                return !(*this == other);
            }

            private:
            friend class range;

            explicit iterator(bool end);
            void load_page();

            u64  _cursor = 0;
            u64  _keys[page_capacity]{};
            leaf _entries[page_capacity]{};
            u32  _count = 0;
            u32  _index = 0;
            bool _end   = true;
        };

        iterator begin() const {
            return iterator(false);
        }

        iterator end() const {
            return iterator(true);
        }
    };

    range all();

    /// Bytes the value occupies on the ABI: 4/8/1 for scalars and the string
    /// length plus terminator for strings.
    u32 value_size(const leaf& entry);

    /// Atomic scalar access.  `load` rejects string entries; `store` rejects
    /// strings, out-of-range u32 values and values that do not fit the kind.
    bool load(const leaf& entry, u64& out);
    bool store(const leaf& entry, u64 value);

    /// String access.  `load_string` copies the current value into `out`
    /// terminator-included and reports its length in `length`; it fails when
    /// `out` is too small.  `store_string` publishes a new immutable value.
    bool load_string(const leaf& entry, span<char> out, usz& length);
    bool store_string(const leaf& entry, span<const char> value);
} // namespace astia::sysvars
