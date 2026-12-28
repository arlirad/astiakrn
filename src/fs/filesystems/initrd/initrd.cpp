#include "initrd.hpp"

#include <astia/api/errno.h>
#include <astia/mapping.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/share.hpp>

#include "../../state.hpp"

namespace astia::fs::filesystems {
    namespace {
        class initrd_file final : public file, public readable, public writable {
            public:
            initrd_file(astia::span<const u8> data, file_permissions permissions)
                : _data(data), _permissions(permissions) {}

            optional<readable&> as_readable() override {
                return *this;
            }

            optional<writable&> as_writable() override {
                return *this;
            }

            // The image is memory: nothing can park, so the vector
            // operations copy straight out of it instead of building an
            // io::request per buffer to reach read_ready().
            core::task<i64> readv(span<const buffer> buffers, u64 offset,
                                  core::cltoken token, bool nonblock) override {
                (void) nonblock;

                i64 total = 0;

                for (usz i = 0; i < buffers.size(); ++i) {
                    const buffer& entry = buffers[i];

                    if (entry.length == 0)
                        continue;

                    if (token.canceled()) {
                        if (total != 0)
                            co_return total;

                        co_return error_t::ecanceled;
                    }

                    const long moved =
                        read_ready(entry.data, static_cast<u32>(entry.length),
                                   offset + static_cast<u64>(total));
                    if (moved < 0) {
                        if (total != 0)
                            co_return total;

                        co_return error_from_errno(-moved);
                    }

                    total += moved;

                    if (static_cast<usz>(moved) < entry.length)
                        break;
                }

                co_return total;
            }

            core::task<i64> writev(span<const buffer> buffers, u64, core::cltoken,
                                   bool) override {
                for (usz i = 0; i < buffers.size(); ++i) {
                    if (buffers[i].length != 0)
                        co_return error_t::erofs;
                }

                co_return i64{0};
            }

            long read_ready(void* buffer, u32 length, u64 offset) override {
                if (buffer == nullptr && length != 0)
                    return -EFAULT;
                if (offset >= _data.size())
                    return 0;
                const usz   available = _data.size() - static_cast<usz>(offset);
                const usz   count     = available < length ? available : length;
                const auto* source    = _data.data() + offset;
                auto*       target    = static_cast<u8*>(buffer);
                for (usz i = 0; i < count; ++i)
                    target[i] = source[i];
                return static_cast<long>(count);
            }

            long write_ready(const void*, u32, u64) override {
                return -EROFS;
            }

            long size() const override {
                return static_cast<long>(_data.size());
            }

            file_mode mode() const override {
                return file_mode(file_type::regular, _permissions);
            }

            private:
            astia::span<const u8> _data;
            file_permissions      _permissions;
        };

        bool copy_path(char* dst, const char* src) {
            if (src == nullptr)
                return false;

            u32 i = 0;

            for (; src[i] != '\0' && i + 1 < path_max; ++i) {
                dst[i] = src[i];
            }

            if (src[i] != '\0')
                return false;

            dst[i] = '\0';

            return true;
        }

        struct child_name_view {
            const char* name   = nullptr;
            u32         length = 0;
            file_type   type   = directory_unknown;
        };

        bool bounded_name_length(const char* name, u32& length) {
            if (name == nullptr)
                return false;

            for (length = 0; length < path_max; ++length) {
                if (name[length] == '\0')
                    return true;
            }

            return false;
        }

        bool names_equal(const char* lhs, u32 lhs_length, const char* rhs,
                         u32 rhs_length) {
            if (lhs == nullptr || rhs == nullptr || lhs_length != rhs_length)
                return false;

            for (u32 i = 0; i < lhs_length; ++i) {
                if (lhs[i] != rhs[i])
                    return false;
            }

            return true;
        }

        int compare_names(const char* lhs, u32 lhs_length, const char* rhs,
                          u32 rhs_length) {
            const u32 common = lhs_length < rhs_length ? lhs_length : rhs_length;

            for (u32 i = 0; i < common; ++i) {
                const u8 left  = static_cast<u8>(lhs[i]);
                const u8 right = static_cast<u8>(rhs[i]);

                if (left != right)
                    return left < right ? -1 : 1;
            }

            if (lhs_length == rhs_length)
                return 0;

            return lhs_length < rhs_length ? -1 : 1;
        }

        /// In-place heap sort: O(n log n) time and O(1) extra memory, so the
        /// duplicate scan in readdir needs no second heap allocation.
        template <typename value_type, typename less_type>
        void sort_values(value_type* values, u32 count, less_type less) {
            if (count < 2)
                return;

            auto sift_down = [&](u32 root, u32 end) {
                while (true) {
                    const u32 child = root * 2 + 1;
                    if (child >= end)
                        return;

                    u32 largest = root;

                    if (less(values[largest], values[child]))
                        largest = child;

                    if (child + 1 < end && less(values[largest], values[child + 1]))
                        largest = child + 1;

                    if (largest == root)
                        return;

                    value_type swap = values[root];

                    values[root]    = values[largest];
                    values[largest] = swap;
                    root            = largest;
                }
            };

            for (u32 start = count / 2; start > 0; --start) {
                sift_down(start - 1, count);
            }

            for (u32 end = count - 1; end > 0; --end) {
                value_type swap = values[0];

                values[0]   = values[end];
                values[end] = swap;

                sift_down(0, end);
            }
        }

        bool name_is_parent_directory(const char* entry_path, u32 entry_length,
                                      const char* path, u32 path_length) {
            if (entry_path == nullptr || entry_length <= path_length)
                return false;

            for (u32 i = 0; i < path_length; ++i) {
                if (entry_path[i] != path[i])
                    return false;
            }

            return entry_path[path_length] == '/';
        }

        bool child_name(const char* directory, u32 directory_length, const char* full,
                        u32 full_length, child_name_view& child) {
            const u32 start = directory_length == 1 ? 1 : directory_length + 1;
            if (start >= full_length)
                return false;

            if (directory_length != 1) {
                for (u32 i = 0; i < directory_length; ++i) {
                    if (full[i] != directory[i])
                        return false;
                }

                if (full[directory_length] != '/')
                    return false;
            }

            u32 end = start;

            while (end < full_length && full[end] != '/') {
                ++end;
            }

            child.name   = full + start;
            child.length = end - start;
            child.type   = end < full_length ? directory_dir : directory_reg;

            return true;
        }

        bool add_file(void* opaque, const initrd::file& source) {
            auto& mount = *static_cast<initrd_mount*>(opaque);

            if (source.directory)
                return mount.add_directory(
                    source.name, file_permissions(static_cast<u16>(source.mode)));

            return mount.add(
                source.name,
                astia::span<const u8>(static_cast<const u8*>(source.data), source.size),
                file_permissions(static_cast<u16>(source.mode)));
        }
    }

    bool initrd_mount::ensure_capacity(u32 needed) {
        if (needed <= _capacity)
            return true;

        u32 capacity = _capacity == 0 ? initrd_initial_entries : _capacity;

        while (capacity < needed) {
            if (capacity > 0x7fffffffu / 2)
                return false;

            capacity *= 2;
        }

        auto storage = mm::heap::alloc_zeroed(sizeof(entry) * capacity);
        if (!storage)
            return false;

        auto* entries = reinterpret_cast<entry*>(storage.value);

        for (u32 i = 0; i < _count; ++i) {
            entries[i] = _entries[i];
        }

        mm::heap::free(_entries);

        _entries  = entries;
        _capacity = capacity;

        return true;
    }

    void initrd_mount::clear() {
        _index.clear();

        delete[] _readdir_entries;

        _readdir_entries = nullptr;
        _readdir_valid   = false;
        _readdir_count   = 0;

        for (u32 i = 0; i < _count; ++i) {
            mm::heap::free(_entries[i].path);
        }

        mm::heap::free(_entries);

        _entries  = nullptr;
        _count    = 0;
        _capacity = 0;
    }

    initrd_mount::~initrd_mount() {
        clear();
    }

    bool initrd_mount::build_index() {
        if (!_index.reserve(_count))
            return false;

        for (u32 i = 0; i < _count; ++i) {
            if (!_index.insert(_entries[i].path, _entries[i].path_length, i + 1))
                return false;
        }

        return true;
    }

    const initrd_mount::entry* initrd_mount::find_entry(const char* path,
                                                        u32         length) const {
        if (_entries == nullptr)
            return nullptr;

        if (_index.empty()) {
            for (u32 i = 0; i < _count; ++i) {
                if (names_equal(_entries[i].path, _entries[i].path_length, path, length))
                    return &_entries[i];
            }

            return nullptr;
        }

        u32 value = 0;

        if (!_index.find(path, length, value))
            return nullptr;

        return &_entries[value - 1];
    }

    bool initrd_mount::add_entry(const char* normalized, u32 length,
                                 astia::span<const u8> data, file_permissions permissions,
                                 file_type type) {
        auto owned = mm::heap::alloc(length + 1);
        if (!owned)
            return false;

        if (!ensure_capacity(_count + 1)) {
            mm::heap::free(owned.value);

            return false;
        }

        for (u32 i = 0; i <= length; ++i) {
            owned.value[i] = static_cast<u8>(normalized[i]);
        }

        entry& appended = _entries[_count++];

        appended.path        = reinterpret_cast<char*>(owned.value);
        appended.path_length = length;
        appended.data        = data;
        appended.permissions = permissions;
        appended.type        = type;

        return true;
    }

    bool initrd_mount::add(const char* path, astia::span<const u8> data,
                           file_permissions permissions) {
        if (_attached || path == nullptr || (data.data() == nullptr && !data.empty()))
            return false;

        char normalized[path_max]{};
        u32  length = 0;

        normalized[0] = '/';

        if (!copy_path(normalized + 1, path) || !bounded_name_length(normalized, length))
            return false;

        if (find_entry(normalized, length) != nullptr)
            return false;

        return add_entry(normalized, length, data, permissions, file_type::regular);
    }

    bool initrd_mount::add_directory(const char* path, file_permissions permissions) {
        if (_attached || path == nullptr || path[0] == '\0')
            return false;

        char normalized[path_max]{};
        u32  length = 0;

        normalized[0] = '/';

        if (!copy_path(normalized + 1, path) || !bounded_name_length(normalized, length))
            return false;

        if (find_entry(normalized, length) != nullptr)
            return true;

        return add_entry(normalized, length, astia::span<const u8>{}, permissions,
                         file_type::directory);
    }

    bool initrd_mount::attach(const initrd::archive& archive) {
        if (_attached)
            return false;

        if (!initrd::each_directory(archive, add_file, this) ||
            !initrd::each(archive, add_file, this)) {
            // A failed parse never publishes this namespace.  Clear the
            // candidate so a caller may retry it, while attached instances
            // remain protected by the guard above.
            clear();

            return false;
        }

        if (!build_index()) {
            clear();

            return false;
        }

        _attached = true;

        return true;
    }

    mm::shptr<open_file> initrd_mount::open_sync(const char* path, u32 flags,
                                                 long* error) {
        (void) flags;
        (void) error;

        u32 length = 0;

        if (!bounded_name_length(path, length))
            return {};

        const entry* found = find_entry(path, length);

        if (found == nullptr || found->type != file_type::regular)
            return {};

        auto file = mm::share<initrd_file>(found->data, found->permissions);

        return file ? mm::share<open_file>(file, flags) : mm::shptr<open_file>{};
    }

    long initrd_mount::mkdir_sync(const char*, const creation_attributes&) {
        return -EROFS;
    }

    long initrd_mount::unlink_sync(const char*, bool) {
        return -EROFS;
    }

    long initrd_mount::rename_sync(const char*, const char*) {
        return -EROFS;
    }

    long initrd_mount::link_sync(const char*, const char*) {
        return -EROFS;
    }

    long initrd_mount::symlink_sync(const char*, const char*,
                                    const creation_attributes&) {
        return -EROFS;
    }

    long initrd_mount::chmod_sync(const char*, file_permissions) {
        return -EROFS;
    }

    long initrd_mount::chmod_verified_sync(const char*, u64, file_permissions) {
        return -EROFS;
    }

    long initrd_mount::chown_sync(const char*, uid_t, gid_t) {
        return -EROFS;
    }

    file_type initrd_mount::node_type_sync(const char* path) const {
        u32 length = 0;

        if (!bounded_name_length(path, length) || length == 0 || path[0] != '/')
            return directory_unknown;

        if (length == 1)
            return directory_dir;

        if (const entry* found = find_entry(path, length))
            return found->type;

        for (u32 i = 0; _entries != nullptr && i < _count; ++i) {
            if (name_is_parent_directory(_entries[i].path, _entries[i].path_length, path,
                                         length))
                return directory_dir;
        }

        return directory_unknown;
    }

    file_mode initrd_mount::node_mode(const char* path) const {
        u32 length = 0;

        if (!bounded_name_length(path, length) || length == 0 || path[0] != '/')
            return {};

        if (length == 1)
            return file_mode(file_type::directory, readonly_directory_permissions);

        if (const entry* found = find_entry(path, length))
            return file_mode(found->type, found->permissions);

        for (u32 i = 0; _entries != nullptr && i < _count; ++i) {
            if (name_is_parent_directory(_entries[i].path, _entries[i].path_length, path,
                                         length))
                return file_mode(file_type::directory, readonly_directory_permissions);
        }

        return {};
    }

    long initrd_mount::read_directory_sync(const char* path, u64 index, char* name,
                                           u32 capacity, file_type* type, u64* inode) {
        u32 path_length = 0;

        if (name == nullptr || type == nullptr || capacity == 0 ||
            !bounded_name_length(path, path_length))
            return -EINVAL;

        core::spinlock_guard guard(_readdir_lock);

        if (_readdir_entries == nullptr) {
            _readdir_entries = new (std::nothrow) u32[_count];
            if (_readdir_entries == nullptr)
                return -ENOMEM;
        }

        if (!_readdir_valid || _readdir_path_length != path_length ||
            !names_equal(_readdir_path, _readdir_path_length, path, path_length)) {
            _readdir_count = 0;

            for (u32 i = 0; i < _count; ++i) {
                child_name_view candidate;

                if (!child_name(path, path_length, _entries[i].path,
                                _entries[i].path_length, candidate))
                    continue;

                _readdir_entries[_readdir_count++] = i;
            }

            // The archive may carry the same child name twice (a file and
            // its directory form, say).  Group equal names by sorting on
            // (name, archive index); the index tie-break puts the first
            // occurrence of a duplicate at the front of its group.  This
            // replaces the old per-entry rescan of every prior entry, which
            // was O(n^2) in the number of children.
            sort_values(_readdir_entries, _readdir_count, [&](u32 lhs, u32 rhs) {
                child_name_view left;
                child_name_view right;

                child_name(path, path_length, _entries[lhs].path,
                           _entries[lhs].path_length, left);
                child_name(path, path_length, _entries[rhs].path,
                           _entries[rhs].path_length, right);

                const int order =
                    compare_names(left.name, left.length, right.name, right.length);

                return order != 0 ? order < 0 : lhs < rhs;
            });

            u32 unique = 0;

            child_name_view previous;

            for (u32 i = 0; i < _readdir_count; ++i) {
                child_name_view current;

                if (!child_name(path, path_length, _entries[_readdir_entries[i]].path,
                                _entries[_readdir_entries[i]].path_length, current))
                    continue;

                if (unique != 0 && names_equal(previous.name, previous.length,
                                               current.name, current.length))
                    continue;

                _readdir_entries[unique++] = _readdir_entries[i];
                previous                   = current;
            }

            _readdir_count = unique;

            // Sorting by name scrambled archive order; readdir still walks
            // the archive in order.
            sort_values(_readdir_entries, _readdir_count,
                        [](u32 lhs, u32 rhs) { return lhs < rhs; });

            for (u32 i = 0; i < path_length; ++i) {
                _readdir_path[i] = path[i];
            }

            _readdir_path[path_length] = '\0';
            _readdir_path_length       = path_length;
            _readdir_valid             = true;
        }

        if (index >= _readdir_count)
            return 0;

        const entry& target = _entries[_readdir_entries[index]];

        child_name_view candidate;

        if (!child_name(path, path_length, target.path, target.path_length, candidate))
            return 0;

        if (candidate.length + 1 > capacity)
            return -ENAMETOOLONG;

        for (u32 j = 0; j < candidate.length; ++j) {
            name[j] = candidate.name[j];
        }

        name[candidate.length] = '\0';
        *type                  = candidate.type;

        if (inode != nullptr)
            *inode = 0;

        return 1;
    }

    bool initrd_filesystem::attach(const initrd::archive& archive) {
        // Publish only a completely parsed archive.  Once published, the
        // instance is immutable: replacing it would leave open_file mount
        // pointers referring to a reset or freed namespace.
        if (_instance)
            return false;

        auto candidate = mm::share<initrd_mount>();

        if (!candidate || !candidate->attach(archive))
            return false;

        _instance = candidate;

        return true;
    }

    fs::mount* initrd_filesystem::mount(const char*) const {
        return _instance.get();
    }

    initrd_filesystem& initrd_type() {
        return detail::lazy_instance(detail::state().initrd_filesystem_instance);
    }
} // namespace astia::fs::filesystems
