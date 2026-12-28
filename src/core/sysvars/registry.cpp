#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/rcu/tree.hpp>
#include <astia/sysvars.hpp>

namespace astia::sysvars {
    namespace {
        using registry = rcu::tree<u64, leaf>;

        // Function-local: a namespace-scope registry would register its
        // destructor in .init_array, and the x86_64 entry runs no static
        // constructors (astiakrn#419).
        registry& entries() {
            static registry value;

            return value;
        }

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

            while (length < path_capacity && text[length] != '\0') {
                ++length;
            }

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

            for (usz i = 0; i <= length; ++i) {
                entry.path[i] = path[i];
            }

            entry.storage = storage;
            entry.hash    = hash_path(path);
            entry.uid     = uid;
            entry.gid     = gid;
            entry.type    = type;
            entry.mode    = static_cast<u16>(mode & permission_mask);

            // A duplicate path - or, defensively, a hash collision - keeps
            // the first registration and reports failure.
            return entries().insert(entry.hash, 0, entry);
        }

        string* string_storage(const leaf& entry) {
            return static_cast<string*>(entry.storage);
        }
    } // namespace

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

    bool register_string(const char* path, string* cell, u16 mode, u32 uid, u32 gid) {
        return register_leaf(path, kind::string, cell, mode, uid, gid);
    }

    optional<leaf> find(const char* path) {
        if (path == nullptr)
            return {};

        const usz length = text_length(path);

        if (length == 0 || length >= path_capacity)
            return {};

        auto entry = entries().retain(hash_path(path));

        if (!entry || !same_path(entry.value.path, path))
            return {};

        return entry.value;
    }

    u32 count() {
        return entries().size();
    }

    range::iterator::iterator(bool end) : _end(end) {
        if (!_end)
            load_page();
    }

    void range::iterator::load_page() {
        rcu::tree_entry<u64, leaf> page[page_capacity]{};

        _count = entries().snapshot(
            _cursor, span<rcu::tree_entry<u64, leaf>>(page, page_capacity));
        _index = 0;

        for (u32 i = 0; i < _count; ++i) {
            _keys[i]    = page[i].key;
            _entries[i] = page[i].value;
        }

        if (_count == 0)
            _end = true;
    }

    const leaf& range::iterator::operator*() const {
        return _entries[_index];
    }

    range::iterator& range::iterator::operator++() {
        if (_end)
            return *this;

        ++_index;

        if (_index < _count)
            return *this;

        const u64 last_key = _keys[_count - 1];

        if (last_key == ~u64{0}) {
            _end = true;

            return *this;
        }

        _cursor = last_key + 1;

        load_page();

        return *this;
    }

    bool range::iterator::operator==(const iterator& other) const {
        if (_end || other._end)
            return _end == other._end;

        return _cursor == other._cursor && _index == other._index;
    }

    range all() {
        return {};
    }

    u32 value_size(const leaf& entry) {
        switch (entry.type) {
        case kind::u32:
            return sizeof(u32);
        case kind::u64:
            return sizeof(u64);
        case kind::boolean:
            return sizeof(bool);
        case kind::string:
            return string_storage(entry)->value_size();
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
        if (entry.type != kind::string)
            return false;

        return string_storage(entry)->load(out, length);
    }

    bool store_string(const leaf& entry, span<const char> value) {
        if (entry.type != kind::string)
            return false;

        return string_storage(entry)->write(value);
    }
} // namespace astia::sysvars
