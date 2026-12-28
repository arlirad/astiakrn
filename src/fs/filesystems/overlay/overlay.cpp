#include "overlay.hpp"

#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/strings.hpp>

#include "../../state.hpp"
#include "../tmpfs/tmpfs.hpp"

namespace astia::fs::filesystems {
    namespace {
        inline constexpr u32 oflag_write = ASTIA_AIO_O_WRONLY;
        inline constexpr u32 oflag_rdwr  = ASTIA_AIO_O_RDWR;
        inline constexpr u32 oflag_trunc = ASTIA_AIO_O_TRUNC;

        /// Copy a NUL-terminated absolute path into `dst`.
        bool copy_path(char* dst, const char* src, u32 capacity) {
            if (dst == nullptr || src == nullptr || src[0] != '/' || capacity == 0)
                return false;

            u32 i = 0;

            for (; src[i] != '\0'; ++i) {
                if (i + 1 >= capacity)
                    return false;

                dst[i] = src[i];
            }

            dst[i] = '\0';

            return true;
        }

        /// Join a directory and a child name into `dst`.
        bool join_child(char* dst, const char* dir, const char* name, u32 capacity) {
            u32 at = 0;

            while (dir[at] != '\0') {
                if (at + 1 >= capacity)
                    return false;

                dst[at] = dir[at];

                ++at;
            }

            if (at != 1) {
                if (at + 1 >= capacity)
                    return false;

                dst[at++] = '/';
            }

            for (u32 i = 0; name[i] != '\0'; ++i) {
                if (at + 1 >= capacity)
                    return false;

                dst[at++] = name[i];
            }

            dst[at] = '\0';

            return true;
        }

        u32 name_length(const char* name) {
            u32 length = 0;

            while (name[length] != '\0') {
                ++length;
            }

            return length;
        }

        bool write_intent(u32 flags) {
            return (flags & (oflag_write | oflag_rdwr | oflag_trunc)) != 0;
        }

        void set_error(long* error, long value) {
            if (error != nullptr)
                *error = value;
        }
    } // namespace

    overlay_mount::overlay_mount(fs::mount* lower, tmpfs_mount* upper)
        : _lower(lower), _upper(upper) {}

    overlay_mount::~overlay_mount() {
        delete[] _readdir_entries;
        delete[] _readdir_names;

        for (u32 i = 0; i < _whiteout_count; ++i) {
            delete[] _whiteouts[i];
        }

        delete[] _whiteouts;
        delete _upper;
    }

    bool overlay_mount::upper_has(const char* path) const {
        return _upper->node_type_sync(path) != directory_unknown;
    }

    bool overlay_mount::whiteouted(const char* path) const {
        core::spinlock_guard guard(_whiteout_lock);

        for (u32 i = 0; i < _whiteout_count; ++i) {
            if (string_equal(_whiteouts[i], path))
                return true;
        }

        return false;
    }

    bool overlay_mount::whiteout_add(const char* path) {
        if (path == nullptr || path[0] != '/')
            return false;

        core::spinlock_guard guard(_whiteout_lock);

        for (u32 i = 0; i < _whiteout_count; ++i) {
            if (string_equal(_whiteouts[i], path))
                return true;
        }

        if (_whiteout_count == _whiteout_capacity) {
            const u32 capacity = _whiteout_capacity == 0 ? 8 : _whiteout_capacity * 2;
            if (capacity < _whiteout_capacity)
                return false;

            char** grown = new char*[capacity]();
            if (grown == nullptr)
                return false;

            for (u32 i = 0; i < _whiteout_count; ++i) {
                grown[i] = _whiteouts[i];
            }

            delete[] _whiteouts;

            _whiteouts         = grown;
            _whiteout_capacity = capacity;
        }

        u32 length = 0;

        while (path[length] != '\0') {
            ++length;
        }

        char* owned = new char[length + 1];
        if (owned == nullptr)
            return false;

        for (u32 i = 0; i <= length; ++i) {
            owned[i] = path[i];
        }

        _whiteouts[_whiteout_count++] = owned;

        return true;
    }

    void overlay_mount::whiteout_remove(const char* path) {
        core::spinlock_guard guard(_whiteout_lock);

        for (u32 i = 0; i < _whiteout_count; ++i) {
            if (!string_equal(_whiteouts[i], path))
                continue;

            delete[] _whiteouts[i];

            for (u32 j = i + 1; j < _whiteout_count; ++j) {
                _whiteouts[j - 1] = _whiteouts[j];
            }

            --_whiteout_count;

            _whiteouts[_whiteout_count] = nullptr;

            return;
        }
    }

    long overlay_mount::ensure_directory(const char* dir) {
        if (string_equal(dir, "/"))
            return 0;

        const file_type upper = _upper->node_type_sync(dir);
        if (upper == directory_dir)
            return 0;

        if (upper != directory_unknown)
            return -ENOTDIR;

        if (_lower->node_type_sync(dir) != directory_dir)
            return -ENOENT;

        const file_mode           mode = _lower->node_mode(dir);
        const creation_attributes attributes{mode.permissions(), _lower->node_uid(dir),
                                             _lower->node_gid(dir)};

        const long rc = _upper->mkdir_sync(dir, attributes);

        if (rc == -EEXIST && _upper->node_type_sync(dir) == directory_dir)
            return 0;

        return rc;
    }

    long overlay_mount::ensure_parent(const char* path) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        char prefix[path_max]{};
        u32  length = 0;

        while (path[length] != '\0') {
            if (length + 1 >= sizeof prefix)
                return -ENAMETOOLONG;

            ++length;
        }

        for (u32 i = 1; i < length; ++i) {
            if (path[i] != '/')
                continue;

            if (!copy_path(prefix, path, sizeof prefix))
                return -ENAMETOOLONG;

            prefix[i] = '\0';

            const long rc = ensure_directory(prefix);

            if (rc < 0)
                return rc;
        }

        return 0;
    }

    long overlay_mount::copy_up_regular(const char*                path,
                                        const creation_attributes& attributes) {
        auto source = _lower->open_sync(path, ASTIA_AIO_O_RDONLY);
        if (!source)
            return -ENOENT;

        const long size = source->size();
        if (size < 0)
            return -EIO;

        const u64 frame = mm::phys_region::frame_size;
        const u64 pages = (static_cast<u64>(size) + frame - 1) / frame;

        if (pages > tmpfs_max_pages)
            return -EFBIG;

        long error = 0;

        auto target = _upper->open_creating_sync(
            path, ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_CREAT | ASTIA_AIO_O_TRUNC, attributes,
            &error);

        if (!target)
            return error != 0 ? error : -EIO;

        u8  buffer[4096];
        u64 offset = 0;

        while (offset < static_cast<u64>(size)) {
            const u64 remaining = static_cast<u64>(size) - offset;
            const u32 want = remaining > sizeof buffer ? static_cast<u32>(sizeof buffer)
                                                       : static_cast<u32>(remaining);

            const long got = source->read(buffer, want, offset);

            if (got < 0)
                return got;

            if (got == 0)
                break;

            long written = 0;

            while (written < got) {
                const long chunk =
                    target->write(buffer + written, static_cast<u32>(got - written),
                                  offset + static_cast<u64>(written));
                if (chunk < 0)
                    return chunk;

                if (chunk == 0)
                    return -EIO;

                written += chunk;
            }

            offset += static_cast<u64>(got);
        }

        return 0;
    }

    long overlay_mount::copy_up(const char* path) {
        invalidate_readdir();

        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        if (string_equal(path, "/"))
            return 0;

        if (upper_has(path))
            return 0;

        if (whiteouted(path))
            return -ENOENT;

        const file_type type = _lower->node_type_sync(path);
        if (type == directory_unknown)
            return -ENOENT;

        long rc = ensure_parent(path);
        if (rc < 0)
            return rc;

        const file_mode           mode = _lower->node_mode(path);
        const creation_attributes attributes{mode.permissions(), _lower->node_uid(path),
                                             _lower->node_gid(path)};

        switch (type) {
        case file_type::directory:
            rc = _upper->mkdir_sync(path, attributes);

            break;
        case file_type::regular:
            rc = copy_up_regular(path, attributes);

            break;
        case file_type::symlink: {
            char target[path_max]{};

            const long length = _lower->readlink_sync(path, target, sizeof target - 1);

            if (length < 0)
                return length;

            target[length] = '\0';
            rc             = _upper->symlink_sync(target, path, attributes);

            break;
        }
        default:
            return -EOPNOTSUPP;
        }

        if (rc == -EEXIST)
            rc = 0;

        return rc;
    }

    bool overlay_mount::directory_empty(const char* path) {
        char name[path_max]{};

        file_type type = directory_unknown;

        const long entries =
            read_directory_sync(path, 0, name, sizeof name, &type, nullptr);

        return entries == 0;
    }

    mm::shptr<open_file> overlay_mount::open_sync(const char* path, u32 flags,
                                                  long* error) {
        if (path == nullptr || path[0] != '/') {
            set_error(error, -EINVAL);

            return {};
        }

        const file_type type = node_type_sync(path);
        if (type == directory_unknown) {
            set_error(error, -ENOENT);

            return {};
        }

        if (upper_has(path))
            return _upper->open_sync(path, flags, error);

        if (type == file_type::directory || !write_intent(flags))
            return _lower->open_sync(path, flags, error);

        const long rc = copy_up(path);
        if (rc < 0) {
            set_error(error, rc);

            return {};
        }

        return _upper->open_sync(path, flags, error);
    }

    mm::shptr<open_file> overlay_mount::open_verified_sync(const char* path, u32 flags,
                                                           u64 inode, long* error) {
        if (path == nullptr || path[0] != '/') {
            set_error(error, -EINVAL);

            return {};
        }

        if (inode != 0) {
            const u64 current = node_inode(path);

            if (current != 0 && current != inode) {
                set_error(error, -EAGAIN);

                return {};
            }
        }

        return open_sync(path, flags, error);
    }

    mm::shptr<open_file> overlay_mount::open_creating_sync(
        const char* path, u32 flags, const creation_attributes& attributes, long* error) {
        invalidate_readdir();

        if (path == nullptr || path[0] != '/') {
            set_error(error, -EINVAL);

            return {};
        }

        const file_type type = node_type_sync(path);
        if (type != directory_unknown) {
            if (type == file_type::directory) {
                set_error(error, -EISDIR);

                return {};
            }

            return open_sync(path, flags, error);
        }

        const long rc = ensure_parent(path);
        if (rc < 0) {
            set_error(error, rc);

            return {};
        }

        auto file = _upper->open_creating_sync(path, flags, attributes, error);
        if (file)
            whiteout_remove(path);

        return file;
    }

    mm::shptr<open_file>
    overlay_mount::open_creating_verified_sync(const char* path, u32 flags, u64 inode,
                                               const creation_attributes& attributes,
                                               long*                      error) {
        invalidate_readdir();

        if (inode != 0) {
            const u64 current = node_inode(path);

            if (current != 0 && current != inode) {
                set_error(error, -EAGAIN);

                return {};
            }
        }

        return open_creating_sync(path, flags, attributes, error);
    }

    void overlay_mount::invalidate_readdir() {
        core::spinlock_guard guard(_readdir_lock);

        _readdir_valid      = false;
        _readdir_count      = 0;
        _readdir_names_used = 0;
    }

    long overlay_mount::append_readdir_entry(const char* name, file_type type,
                                             u64 inode) {
        const u32 length = name_length(name);

        if (_readdir_count == _readdir_capacity) {
            const u32 next = _readdir_capacity == 0 ? 16 : _readdir_capacity * 2;

            cached_entry* grown = new (std::nothrow) cached_entry[next];

            if (grown == nullptr)
                return -ENOMEM;

            for (u32 i = 0; i < _readdir_count; ++i) {
                grown[i] = _readdir_entries[i];
            }

            delete[] _readdir_entries;

            _readdir_entries  = grown;
            _readdir_capacity = next;
        }

        if (_readdir_names_used + length + 1 > _readdir_names_capacity) {
            u32 next = _readdir_names_capacity == 0 ? 256 : _readdir_names_capacity;

            while (next < _readdir_names_used + length + 1) {
                next *= 2;
            }

            char* grown = new (std::nothrow) char[next];
            if (grown == nullptr)
                return -ENOMEM;

            for (u32 i = 0; i < _readdir_names_used; ++i) {
                grown[i] = _readdir_names[i];
            }

            delete[] _readdir_names;

            _readdir_names          = grown;
            _readdir_names_capacity = next;
        }

        cached_entry& entry = _readdir_entries[_readdir_count++];

        entry.offset = _readdir_names_used;
        entry.length = length;
        entry.type   = type;
        entry.inode  = inode;

        for (u32 i = 0; i < length; ++i) {
            _readdir_names[_readdir_names_used++] = name[i];
        }

        _readdir_names[_readdir_names_used++] = '\0';

        return 0;
    }

    long overlay_mount::build_readdir(const char* path) {
        _readdir_count      = 0;
        _readdir_names_used = 0;

        char entry_name[path_max]{};
        char child[path_max]{};

        file_type entry_type = directory_unknown;

        u64 entry_inode = 0;

        // Upper entries shadow the lower namespace and are enumerated first.
        for (u64 i = 0;; ++i) {
            const long rc = _upper->read_directory_sync(
                path, i, entry_name, sizeof entry_name, &entry_type, &entry_inode);
            if (rc <= 0) {
                if (rc < 0 && rc != -ENOTDIR)
                    return rc;

                break;
            }

            if (!join_child(child, path, entry_name, sizeof child))
                return -ENAMETOOLONG;

            if (whiteouted(child))
                continue;

            const long added = append_readdir_entry(entry_name, entry_type, entry_inode);
            if (added < 0)
                return added;
        }

        // Lower entries the upper layer does not shadow.
        for (u64 i = 0;; ++i) {
            const long rc = _lower->read_directory_sync(
                path, i, entry_name, sizeof entry_name, &entry_type, &entry_inode);
            if (rc <= 0) {
                if (rc < 0 && rc != -ENOTDIR)
                    return rc;

                break;
            }

            if (!join_child(child, path, entry_name, sizeof child))
                return -ENAMETOOLONG;

            if (whiteouted(child))
                continue;

            if (_upper->node_type_sync(child) != directory_unknown)
                continue;

            const long added = append_readdir_entry(entry_name, entry_type, 0);
            if (added < 0)
                return added;
        }

        u32 used = 0;

        while (path[used] != '\0' && used + 1 < sizeof _readdir_path) {
            _readdir_path[used] = path[used];

            ++used;
        }

        _readdir_path[used] = '\0';
        _readdir_valid      = true;

        return 0;
    }

    long overlay_mount::read_directory_sync(const char* path, u64 index, char* name,
                                            u32 capacity, file_type* type, u64* inode) {
        if (path == nullptr || name == nullptr || type == nullptr || capacity == 0)
            return -EINVAL;

        if (node_type_sync(path) != directory_dir)
            return -ENOTDIR;

        core::spinlock_guard guard(_readdir_lock);

        if (!_readdir_valid || !string_equal(_readdir_path, path)) {
            const long rc = build_readdir(path);
            if (rc < 0) {
                _readdir_valid = false;

                return rc;
            }
        }

        if (index >= _readdir_count)
            return 0;

        const cached_entry& entry = _readdir_entries[index];

        if (entry.length + 1 > capacity)
            return -ENAMETOOLONG;

        for (u32 i = 0; i <= entry.length; ++i) {
            name[i] = _readdir_names[entry.offset + i];
        }

        *type = entry.type;

        if (inode != nullptr)
            *inode = entry.inode;

        return 1;
    }

    long overlay_mount::read_directory_node_sync(u64 inode, u64 index, char* name,
                                                 u32 capacity, file_type* type,
                                                 u64* out_inode) {
        if (inode == 0)
            return -ENOENT;

        char path[path_max]{};

        const long rc = _upper->node_path(inode, path, sizeof path);

        if (rc < 0)
            return rc;

        return read_directory_sync(path, index, name, capacity, type, out_inode);
    }

    long overlay_mount::mkdir_sync(const char*                path,
                                   const creation_attributes& attributes) {
        invalidate_readdir();

        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        if (string_equal(path, "/"))
            return -EEXIST;

        if (node_type_sync(path) != directory_unknown)
            return -EEXIST;

        long rc = ensure_parent(path);
        if (rc < 0)
            return rc;

        rc = _upper->mkdir_sync(path, attributes);
        if (rc == 0)
            whiteout_remove(path);

        return rc;
    }

    long overlay_mount::mkfifo_sync(const char*                path,
                                    const creation_attributes& attributes) {
        invalidate_readdir();

        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        if (string_equal(path, "/"))
            return -EEXIST;

        if (node_type_sync(path) != directory_unknown)
            return -EEXIST;

        long rc = ensure_parent(path);
        if (rc < 0)
            return rc;

        rc = _upper->mkfifo_sync(path, attributes);
        if (rc == 0)
            whiteout_remove(path);

        return rc;
    }

    long overlay_mount::unlink_sync(const char* path, bool directory) {
        invalidate_readdir();

        return unlink_verified_sync(path, directory, 0);
    }

    long overlay_mount::unlink_verified_sync(const char* path, bool directory,
                                             u64 inode) {
        invalidate_readdir();

        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        if (string_equal(path, "/"))
            return -EEXIST;

        const bool in_upper = upper_has(path);

        const file_type upper_type =
            in_upper ? _upper->node_type_sync(path) : directory_unknown;
        const file_type lower_type =
            whiteouted(path) ? directory_unknown : _lower->node_type_sync(path);

        const file_type type = upper_type != directory_unknown ? upper_type : lower_type;

        if (type == directory_unknown)
            return -ENOENT;

        if (directory && type != directory_dir)
            return -ENOTDIR;

        if (!directory && type == directory_dir)
            return -EISDIR;

        if (inode != 0) {
            const u64 current = in_upper ? _upper->node_inode(path) : 0;

            if (current != 0 && current != inode)
                return -EAGAIN;
        }

        if (type == directory_dir && !directory_empty(path))
            return -ENOTEMPTY;

        if (in_upper) {
            const long rc = _upper->unlink_sync(path, directory);
            if (rc < 0)
                return rc;
        }

        // The lower layer still names the node (or shadows it): hide it.
        if (lower_type != directory_unknown) {
            if (!whiteout_add(path))
                return -ENOMEM;
        }

        return 0;
    }

    long overlay_mount::rename_sync(const char* old_path, const char* new_path) {
        invalidate_readdir();

        return rename_verified_sync(old_path, new_path, 0);
    }

    long overlay_mount::rename_verified_sync(const char* old_path, const char* new_path,
                                             u64 inode) {
        invalidate_readdir();

        if (old_path == nullptr || new_path == nullptr || old_path[0] != '/' ||
            new_path[0] != '/')
            return -EINVAL;

        if (string_equal(old_path, "/"))
            return -EBUSY;

        if (string_equal(old_path, new_path))
            return 0;

        const bool old_upper = upper_has(old_path);

        const file_type old_lower_type =
            whiteouted(old_path) ? directory_unknown : _lower->node_type_sync(old_path);

        if (!old_upper && old_lower_type == directory_unknown)
            return -ENOENT;

        const file_type old_type =
            old_upper ? _upper->node_type_sync(old_path) : old_lower_type;

        if (inode != 0) {
            const u64 current = old_upper ? _upper->node_inode(old_path) : 0;

            if (current != 0 && current != inode)
                return -EAGAIN;
        }

        // Renaming a lower directory would have to merge two subtrees; the
        // kernel overlay keeps that unsupported, exactly like overlayfs
        // without redirect directories.
        if (old_type == directory_dir && old_lower_type == directory_dir)
            return -EXDEV;

        const bool new_upper = upper_has(new_path);

        const file_type new_lower_type =
            whiteouted(new_path) ? directory_unknown : _lower->node_type_sync(new_path);
        const file_type new_type =
            new_upper ? _upper->node_type_sync(new_path) : new_lower_type;

        if (new_type != directory_unknown) {
            if (old_type == directory_dir && new_type != directory_dir)
                return -ENOTDIR;

            if (old_type != directory_dir && new_type == directory_dir)
                return -EISDIR;

            if (new_type == directory_dir && !directory_empty(new_path))
                return -ENOTEMPTY;
        }

        long rc = ensure_parent(new_path);
        if (rc < 0)
            return rc;

        if (!old_upper) {
            rc = copy_up(old_path);
            if (rc < 0)
                return rc;
        }

        rc = _upper->rename_sync(old_path, new_path);
        if (rc < 0)
            return rc;

        if (old_lower_type != directory_unknown) {
            if (!whiteout_add(old_path))
                return -ENOMEM;
        }
        else {
            whiteout_remove(old_path);
        }

        // The renamed file now lives in the upper layer at new_path, so it
        // covers any lower entry there; a whiteout would hide it again
        // (node_type_sync() consults the whiteouts before the upper layer).
        whiteout_remove(new_path);

        return 0;
    }

    long overlay_mount::link_sync(const char* old_path, const char* new_path) {
        invalidate_readdir();

        if (old_path == nullptr || new_path == nullptr || old_path[0] != '/' ||
            new_path[0] != '/')
            return -EINVAL;

        if (node_type_sync(old_path) == directory_unknown)
            return -ENOENT;

        if (node_type_sync(new_path) != directory_unknown)
            return -EEXIST;

        long rc = ensure_parent(new_path);
        if (rc < 0)
            return rc;

        if (!upper_has(old_path)) {
            rc = copy_up(old_path);
            if (rc < 0)
                return rc;
        }

        rc = _upper->link_sync(old_path, new_path);
        if (rc == 0)
            whiteout_remove(new_path);

        return rc;
    }

    long overlay_mount::symlink_sync(const char* target, const char* path,
                                     const creation_attributes& attributes) {
        invalidate_readdir();

        if (target == nullptr || path == nullptr || path[0] != '/')
            return -EINVAL;

        if (node_type_sync(path) != directory_unknown)
            return -EEXIST;

        long rc = ensure_parent(path);
        if (rc < 0)
            return rc;

        rc = _upper->symlink_sync(target, path, attributes);
        if (rc == 0)
            whiteout_remove(path);

        return rc;
    }

    long overlay_mount::readlink_sync(const char* path, char* buffer,
                                      u32 capacity) const {
        if (path == nullptr || path[0] != '/' || buffer == nullptr || capacity == 0)
            return -EINVAL;

        if (whiteouted(path))
            return -ENOENT;

        if (_upper->node_type_sync(path) == file_type::symlink)
            return _upper->readlink_sync(path, buffer, capacity);

        return _lower->readlink_sync(path, buffer, capacity);
    }

    file_type overlay_mount::node_type_sync(const char* path) const {
        if (path == nullptr || path[0] != '/')
            return directory_unknown;

        if (whiteouted(path))
            return directory_unknown;

        const file_type upper = _upper->node_type_sync(path);
        if (upper != directory_unknown)
            return upper;

        return _lower->node_type_sync(path);
    }

    file_mode overlay_mount::node_mode(const char* path) const {
        if (path == nullptr || path[0] != '/')
            return {};

        if (whiteouted(path))
            return {};

        if (upper_has(path))
            return _upper->node_mode(path);

        return _lower->node_mode(path);
    }

    u64 overlay_mount::node_inode(const char* path) const {
        if (path == nullptr || path[0] != '/')
            return 0;

        if (whiteouted(path))
            return 0;

        if (!upper_has(path))
            return 0;

        return _upper->node_inode(path);
    }

    long overlay_mount::node_path(u64 inode, char* buffer, u32 capacity) const {
        return _upper->node_path(inode, buffer, capacity);
    }

    uid_t overlay_mount::node_uid(const char* path) const {
        if (path == nullptr || path[0] != '/' || whiteouted(path))
            return {};

        if (upper_has(path))
            return _upper->node_uid(path);

        return _lower->node_uid(path);
    }

    gid_t overlay_mount::node_gid(const char* path) const {
        if (path == nullptr || path[0] != '/' || whiteouted(path))
            return {};

        if (upper_has(path))
            return _upper->node_gid(path);

        return _lower->node_gid(path);
    }

    file_timestamps overlay_mount::node_timestamps(const char* path) const {
        if (path == nullptr || path[0] != '/' || whiteouted(path))
            return {};

        if (upper_has(path))
            return _upper->node_timestamps(path);

        return _lower->node_timestamps(path);
    }

    long overlay_mount::chmod_sync(const char* path, file_permissions permissions) {
        invalidate_readdir();

        if (node_type_sync(path) == directory_unknown)
            return -ENOENT;

        const long rc = copy_up(path);
        if (rc < 0)
            return rc;

        return _upper->chmod_sync(path, permissions);
    }

    long overlay_mount::chmod_verified_sync(const char* path, u64 inode,
                                            file_permissions permissions) {
        invalidate_readdir();

        if (node_type_sync(path) == directory_unknown)
            return -ENOENT;

        if (inode != 0) {
            const u64 current = node_inode(path);

            if (current != 0 && current != inode)
                return -EAGAIN;
        }

        const long rc = copy_up(path);
        if (rc < 0)
            return rc;

        return _upper->chmod_sync(path, permissions);
    }

    long overlay_mount::chown_sync(const char* path, uid_t uid, gid_t gid) {
        invalidate_readdir();

        if (node_type_sync(path) == directory_unknown)
            return -ENOENT;

        const long rc = copy_up(path);
        if (rc < 0)
            return rc;

        return _upper->chown_sync(path, uid, gid);
    }

    long overlay_mount::chown_verified_sync(const char* path, u64 inode, uid_t uid,
                                            gid_t gid) {
        invalidate_readdir();

        if (node_type_sync(path) == directory_unknown)
            return -ENOENT;

        if (inode != 0) {
            const u64 current = node_inode(path);

            if (current != 0 && current != inode)
                return -EAGAIN;
        }

        const long rc = copy_up(path);
        if (rc < 0)
            return rc;

        return _upper->chown_sync(path, uid, gid);
    }

    fs::mount* overlay_filesystem::mount(const char* source) const {
        (void) source;

        if (_lower == nullptr)
            return nullptr;

        // The upper layer is where a development session creates and copies
        // up files, so give it the full node budget instead of the small
        // production /tmp default.
        auto* upper = new tmpfs_mount();
        if (upper == nullptr)
            return nullptr;

        auto* result = new overlay_mount(_lower, upper);
        if (result == nullptr) {
            delete upper;

            return nullptr;
        }

        return result;
    }

    void overlay_filesystem::destroy_mount(fs::mount* value) const {
        delete static_cast<overlay_mount*>(value);
    }

    bool overlay_filesystem::attach(fs::mount* lower) {
        if (lower == nullptr || _lower != nullptr)
            return false;

        _lower = lower;

        return true;
    }

    overlay_filesystem& overlay_type() {
        return detail::lazy_instance(detail::state().overlay_filesystem_instance);
    }
} // namespace astia::fs::filesystems
