#pragma once

#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/optional.hpp>
#include <astia/span.hpp>

namespace astia::sysvars {
    /// Longest accepted tunable path, including the terminator.
    inline constexpr usz path_capacity = 128;

    /// Largest string buffer a tunable may register.  The buffer size
    /// includes the terminator, so the longest value is one byte shorter.
    inline constexpr u32 string_capacity_max = 256;

    enum class kind : u8 {
        u32,
        u64,
        boolean,
        string,
    };

    /// One registered tunable as published by find().  The registry owns the
    /// descriptor but never the storage: the registrant keeps the variable
    /// (or buffer) alive for as long as the entry may be looked up.
    ///
    /// Scalar storage is an astia::atomic<T>: owners read it with a plain
    /// load, and the registry and the sysctl writer use the same atomic API,
    /// so a value is never torn.  String storage is a caller-owned buffer
    /// protected by one registry-wide lock.
    struct leaf {
        char  path[path_capacity]{};
        void* storage  = nullptr;
        u64   hash     = 0;
        u32   capacity = 0;
        u32   uid      = 0;
        u32   gid      = 0;
        kind  type     = kind::u32;
        u16   mode     = 0;
    };

    /// Register a tunable.  `path` is a dotted name ("vm.swappiness"), unique
    /// across the registry; `mode` uses the usual permission bits and `uid`/
    /// `gid` own it for the sysctl permission check.  For strings `capacity`
    /// is the size of `buffer` in bytes, terminator included.
    ///
    /// Registration fails for a null or empty path, a path at least
    /// path_capacity long, a taken path, a string capacity outside
    /// [2, string_capacity_max], or allocation failure.  The storage must
    /// outlive the registration.
    bool register_u32(const char* path, astia::atomic<u32>* value, u16 mode = 0644,
                      u32 uid = 0, u32 gid = 0);
    bool register_u64(const char* path, astia::atomic<u64>* value, u16 mode = 0644,
                      u32 uid = 0, u32 gid = 0);
    bool register_bool(const char* path, astia::atomic<bool>* value, u16 mode = 0644,
                       u32 uid = 0, u32 gid = 0);
    bool register_string(const char* path, char* buffer, u32 capacity, u16 mode = 0644,
                         u32 uid = 0, u32 gid = 0);

    /// Look up a tunable by exact path.  Lock-free; the returned descriptor is
    /// a snapshot and its storage pointer stays valid while the registrant
    /// lives.  Unknown paths and hash collisions both report empty.
    optional<leaf> find(const char* path);

    /// Number of registered tunables.
    u32 count();

    /// Bytes the value occupies on the ABI: 4/8/1 for scalars and the string
    /// length plus terminator for strings.
    u32 value_size(const leaf& entry);

    /// Atomic scalar access.  `load` rejects string entries; `store` rejects
    /// strings, out-of-range u32 values and values that do not fit the kind.
    bool load(const leaf& entry, u64& out);
    bool store(const leaf& entry, u64 value);

    /// String access.  `load_string` copies the current value into `out`
    /// terminator-included and reports its length in `length`; it fails when
    /// `out` is too small.  `store_string` copies `value` and appends the
    /// terminator, so embedded NUL bytes truncate the stored value; it fails
    /// when the result does not fit the registered capacity.
    bool load_string(const leaf& entry, span<char> out, usz& length);
    bool store_string(const leaf& entry, span<const char> value);
} // namespace astia::sysvars
