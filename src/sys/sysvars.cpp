#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/rcu/tree.hpp>
#include <astia/sysvars.hpp>

namespace astia::sysvars {
    namespace {
        using registry = rcu::tree<u64, leaf>;

        constinit registry entries;

        /// Serialises every string read and write.  Scalars never take it:
        /// their access is atomic on the storage itself.
        constinit core::spinlock string_lock;

        constexpr u16 permission_mask = 07777;

        u64 hash_path(const char* path) {
            // FNV-1a over the path bytes up to the terminator.
            u64 hash = 0xcbf29ce484222325ull;

            for (usz i = 0; path[i] != '\0'; ++i) {
                hash ^= static_cast<u8>(path[i]);
                hash *= 0x100000001b3ull;
            }

            return hash;
        }

        usz text_length(const char* text) {
            usz length = 0;

            while (length < path_capacity && text[length] != '\0')
                ++length;

            return length;
        }

        bool same_path(const char* left, const char* right) {
            for (usz i = 0;; ++i) {
                if (left[i] != right[i])
                    return false;

                if (left[i] == '\0')
                    return true;
            }
        }

        bool register_leaf(const char* path, kind type, void* storage, u32 capacity,
                           u16 mode, u32 uid, u32 gid) {
            if (path == nullptr || storage == nullptr)
                return false;

            const usz length = text_length(path);

            if (length == 0 || length >= path_capacity)
                return false;

            if (type == kind::string) {
                if (capacity < 2 || capacity > string_capacity_max)
                    return false;
            }
            else if (capacity != 0) {
                return false;
            }

            leaf entry{};

            for (usz i = 0; i <= length; ++i)
                entry.path[i] = path[i];

            entry.storage  = storage;
            entry.hash     = hash_path(path);
            entry.capacity = capacity;
            entry.uid      = uid;
            entry.gid      = gid;
            entry.type     = type;
            entry.mode     = static_cast<u16>(mode & permission_mask);

            // A duplicate path - or, defensively, a hash collision - keeps
            // the first registration and reports failure.
            return entries.insert(entry.hash, 0, entry);
        }

        usz stored_length(const leaf& entry) {
            const auto* buffer = static_cast<const char*>(entry.storage);

            usz length = 0;

            while (length + 1 < entry.capacity && buffer[length] != '\0')
                ++length;

            return length;
        }
    } // namespace

    bool register_u32(const char* path, atomic<u32>* value, u16 mode, u32 uid, u32 gid) {
        return register_leaf(path, kind::u32, value, 0, mode, uid, gid);
    }

    bool register_u64(const char* path, atomic<u64>* value, u16 mode, u32 uid, u32 gid) {
        return register_leaf(path, kind::u64, value, 0, mode, uid, gid);
    }

    bool register_bool(const char* path, atomic<bool>* value, u16 mode, u32 uid,
                       u32 gid) {
        return register_leaf(path, kind::boolean, value, 0, mode, uid, gid);
    }

    bool register_string(const char* path, char* buffer, u32 capacity, u16 mode, u32 uid,
                         u32 gid) {
        return register_leaf(path, kind::string, buffer, capacity, mode, uid, gid);
    }

    optional<leaf> find(const char* path) {
        if (path == nullptr)
            return {};

        const usz length = text_length(path);

        if (length == 0 || length >= path_capacity)
            return {};

        auto entry = entries.retain(hash_path(path));

        if (!entry || !same_path(entry.value.path, path))
            return {};

        return entry.value;
    }

    u32 count() {
        return entries.size();
    }

    u32 value_size(const leaf& entry) {
        switch (entry.type) {
        case kind::u32:
            return sizeof(u32);
        case kind::u64:
            return sizeof(u64);
        case kind::boolean:
            return sizeof(bool);
        case kind::string: {
            core::spinlock_guard guard(string_lock);

            return static_cast<u32>(stored_length(entry) + 1);
        }
        }

        return 0;
    }

    bool load(const leaf& entry, u64& out) {
        switch (entry.type) {
        case kind::u32:
            out = static_cast<atomic<u32>*>(entry.storage)->load(memory_order::acquire);

            return true;
        case kind::u64:
            out = static_cast<atomic<u64>*>(entry.storage)->load(memory_order::acquire);

            return true;
        case kind::boolean:
            out = static_cast<atomic<bool>*>(entry.storage)->load(memory_order::acquire)
                      ? 1
                      : 0;

            return true;
        case kind::string:
            return false;
        }

        return false;
    }

    bool store(const leaf& entry, u64 value) {
        switch (entry.type) {
        case kind::u32:
            if (value > 0xffffffffull)
                return false;

            static_cast<atomic<u32>*>(entry.storage)
                ->store(static_cast<u32>(value), memory_order::release);

            return true;
        case kind::u64:
            static_cast<atomic<u64>*>(entry.storage)->store(value, memory_order::release);

            return true;
        case kind::boolean:
            static_cast<atomic<bool>*>(entry.storage)
                ->store(value != 0, memory_order::release);

            return true;
        case kind::string:
            return false;
        }

        return false;
    }

    bool load_string(const leaf& entry, span<char> out, usz& length) {
        if (entry.type != kind::string || out.empty())
            return false;

        core::spinlock_guard guard(string_lock);

        const usz size = stored_length(entry);

        if (out.size() < size + 1)
            return false;

        const auto* buffer = static_cast<const char*>(entry.storage);

        for (usz i = 0; i < size; ++i)
            out[i] = buffer[i];

        out[size] = '\0';
        length    = size;

        return true;
    }

    bool store_string(const leaf& entry, span<const char> value) {
        if (entry.type != kind::string || value.size() + 1 > entry.capacity)
            return false;

        core::spinlock_guard guard(string_lock);

        auto* buffer = static_cast<char*>(entry.storage);

        for (usz i = 0; i < value.size(); ++i)
            buffer[i] = value[i];

        buffer[value.size()] = '\0';

        return true;
    }
} // namespace astia::sysvars
