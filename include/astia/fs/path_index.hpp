#pragma once

#include <astia/common.hpp>

#include <new>

namespace astia::fs {
    /// Open-addressed index from a path string to a small payload.
    ///
    /// The index borrows the key strings: the caller owns them and keeps them
    /// alive (and unchanged) for as long as they are indexed.  Slots use
    /// linear probing with tombstones, so erasing a key never moves the
    /// others.  It is meant for filesystem name tables: the initrd indexes
    /// its immutable entries once, tmpfs and ext4 can maintain it beside
    /// their entry tables.
    class path_index {
        public:
        path_index()                             = default;
        path_index(const path_index&)            = delete;
        path_index& operator=(const path_index&) = delete;

        ~path_index() {
            clear();
        }

        u32 size() const {
            return _count;
        }

        bool empty() const {
            return _count == 0;
        }

        /// Allocate room for `entries` keys (rounded up to a power of two).
        bool reserve(u32 entries) {
            u32 capacity = 8;

            while (capacity < entries * 2) {
                capacity <<= 1;
            }

            if (capacity <= _capacity)
                return true;

            slot* slots = new (std::nothrow) slot[capacity];
            if (slots == nullptr)
                return false;

            for (u32 i = 0; i < _capacity; ++i) {
                if (_slots[i].key == nullptr)
                    continue;

                u32 position = hash(_slots[i].prefix, _slots[i].key, _slots[i].length) &
                               (capacity - 1);

                while (slots[position].key != nullptr) {
                    position = (position + 1) & (capacity - 1);
                }

                slots[position] = _slots[i];
            }

            delete[] _slots;

            _slots      = slots;
            _capacity   = capacity;
            _tombstones = 0;

            return true;
        }

        bool insert(const char* key, u32 length, u32 value) {
            return insert(0, key, length, value);
        }

        bool find(const char* key, u32 length, u32& value) const {
            return find(0, key, length, value);
        }

        bool erase(const char* key, u32 length) {
            return erase(0, key, length);
        }

        /// Prefix-aware variants: the prefix scopes a name, so a filesystem
        /// can index a child by its parent id without copying a path.
        bool insert(u64 prefix, const char* key, u32 length, u32 value) {
            if (key == nullptr)
                return false;

            if (_capacity == 0 && !reserve(8))
                return false;

            if ((_count + _tombstones + 1) * 4 > _capacity * 3 &&
                !reserve(_count * 2 + 8))
                return false;

            u32 position  = hash(prefix, key, length) & (_capacity - 1);
            u32 tombstone = ~u32{0};

            while (true) {
                slot& current = _slots[position];

                if (current.key == nullptr && current.length == 0) {
                    if (tombstone != ~u32{0}) {
                        position = tombstone;

                        --_tombstones;
                    }

                    _slots[position] = {prefix, key, length, value};

                    ++_count;

                    return true;
                }

                if (current.key == nullptr) {
                    if (tombstone == ~u32{0})
                        tombstone = position;
                }
                else if (current.prefix == prefix &&
                         equal(current.key, current.length, key, length)) {
                    current.value = value;

                    return true;
                }

                position = (position + 1) & (_capacity - 1);
            }
        }

        bool find(u64 prefix, const char* key, u32 length, u32& value) const {
            if (key == nullptr || _capacity == 0)
                return false;

            u32 position = hash(prefix, key, length) & (_capacity - 1);

            while (true) {
                const slot& current = _slots[position];

                if (current.key == nullptr && current.length == 0)
                    return false;

                if (current.key != nullptr && current.prefix == prefix &&
                    equal(current.key, current.length, key, length)) {
                    value = current.value;

                    return true;
                }

                position = (position + 1) & (_capacity - 1);
            }
        }

        bool erase(u64 prefix, const char* key, u32 length) {
            if (key == nullptr || _capacity == 0)
                return false;

            u32 position = hash(prefix, key, length) & (_capacity - 1);

            while (true) {
                slot& current = _slots[position];

                if (current.key == nullptr && current.length == 0)
                    return false;

                if (current.key != nullptr && current.prefix == prefix &&
                    equal(current.key, current.length, key, length)) {
                    current.key    = nullptr;
                    current.length = ~u32{0};

                    --_count;
                    ++_tombstones;

                    return true;
                }

                position = (position + 1) & (_capacity - 1);
            }
        }

        void clear() {
            delete[] _slots;

            _slots      = nullptr;
            _capacity   = 0;
            _count      = 0;
            _tombstones = 0;
        }

        private:
        struct slot {
            u64         prefix = 0;
            const char* key    = nullptr;
            u32         length = 0;
            u32         value  = 0;
        };

        static u32 hash(u64 prefix, const char* key, u32 length) {
            u32 value = 2166136261u;

            for (u32 i = 0; i < sizeof prefix; ++i) {
                value ^= static_cast<u8>(prefix >> (i * 8));
                value *= 16777619u;
            }

            for (u32 i = 0; i < length; ++i) {
                value ^= static_cast<u8>(key[i]);
                value *= 16777619u;
            }

            return value;
        }

        static bool equal(const char* first, u32 first_length, const char* second,
                          u32 second_length) {
            if (first_length != second_length)
                return false;

            for (u32 i = 0; i < first_length; ++i) {
                if (first[i] != second[i])
                    return false;
            }

            return true;
        }

        slot* _slots      = nullptr;
        u32   _capacity   = 0;
        u32   _count      = 0;
        u32   _tombstones = 0;
    };
} // namespace astia::fs
