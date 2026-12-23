#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/rcu/tree.hpp>
#include <astia/sysvars.hpp>

#include <new>

namespace astia::sysvars {
    namespace {
        using registry = rcu::tree<u64, leaf>;

        constinit registry entries;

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

        bool register_leaf(const char* path, kind type, void* storage, u16 mode, u32 uid,
                           u32 gid) {
            if (path == nullptr || storage == nullptr)
                return false;

            const usz length = text_length(path);

            if (length == 0 || length >= path_capacity)
                return false;

            leaf entry{};

            for (usz i = 0; i <= length; ++i)
                entry.path[i] = path[i];

            entry.storage = storage;
            entry.hash    = hash_path(path);
            entry.uid     = uid;
            entry.gid     = gid;
            entry.type    = type;
            entry.mode    = static_cast<u16>(mode & permission_mask);

            // A duplicate path - or, defensively, a hash collision - keeps
            // the first registration and reports failure.
            return entries.insert(entry.hash, 0, entry);
        }

        string_cell* string_storage(const leaf& entry) {
            return static_cast<string_cell*>(entry.storage);
        }
    } // namespace

    bool string_cell::write(span<const char> value) {
        if (value.size() + 1 > string_capacity_max)
            return false;

        auto* payload = new (std::nothrow) text;
        if (payload == nullptr)
            return false;

        payload->length = static_cast<u32>(value.size());

        for (usz i = 0; i < value.size(); ++i)
            payload->bytes[i] = value[i];

        payload->bytes[value.size()] = '\0';

        // A failed control-block allocation destroys the payload and leaves
        // the previous value published.
        text_ptr next(payload);

        if (!next)
            return false;

        text_ptr previous;

        {
            core::spinlock_guard guard(_lock);

            previous = static_cast<text_ptr&&>(_value);
            _value   = static_cast<text_ptr&&>(next);
        }

        // `previous` is released here, outside the lock: the last snapshot
        // may free the old text in this thread.
        return true;
    }

    bool string_cell::write(const char* value) {
        if (value == nullptr)
            return false;

        usz length = 0;

        while (length < string_capacity_max && value[length] != '\0')
            ++length;

        return write(span<const char>(value, length));
    }

    bool register_u32(const char* path, atomic<u32>* value, u16 mode, u32 uid, u32 gid) {
        return register_leaf(path, kind::u32, value, mode, uid, gid);
    }

    bool register_u64(const char* path, atomic<u64>* value, u16 mode, u32 uid, u32 gid) {
        return register_leaf(path, kind::u64, value, mode, uid, gid);
    }

    bool register_bool(const char* path, atomic<bool>* value, u16 mode, u32 uid,
                       u32 gid) {
        return register_leaf(path, kind::boolean, value, mode, uid, gid);
    }

    bool register_string(const char* path, string_cell* cell, u16 mode, u32 uid,
                         u32 gid) {
        return register_leaf(path, kind::string, cell, mode, uid, gid);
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
            const auto snapshot = string_storage(entry)->read();

            return snapshot ? snapshot->length + 1 : 1;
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

        // The snapshot keeps the immutable text alive through the copy, so
        // the actual bytes are read without the cell lock.
        const auto snapshot = string_storage(entry)->read();

        length = snapshot ? snapshot->length : 0;

        if (out.size() < length + 1)
            return false;

        for (usz i = 0; i < length; ++i)
            out[i] = snapshot->bytes[i];

        out[length] = '\0';

        return true;
    }

    bool store_string(const leaf& entry, span<const char> value) {
        if (entry.type != kind::string)
            return false;

        return string_storage(entry)->write(value);
    }
} // namespace astia::sysvars
