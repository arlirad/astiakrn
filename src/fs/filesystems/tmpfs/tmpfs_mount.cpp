#include <astia/mm/share.hpp>

#include "tmpfs_internal.hpp"

#include <new>

namespace astia::fs::filesystems {
    using tmpfs_detail::oflag_access;
    using tmpfs_detail::oflag_creat;
    using tmpfs_detail::oflag_directory;
    using tmpfs_detail::oflag_excl;
    using tmpfs_detail::oflag_rdwr;
    using tmpfs_detail::oflag_readonly;
    using tmpfs_detail::oflag_trunc;
    using tmpfs_detail::oflag_write;
    using tmpfs_detail::set_error;

    namespace {
        u32 text_length(const char* text) {
            u32 length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            return length;
        }

        long immediate_io(tmpfs_file& file, const void* buffer, u32 length, u64 offset,
                          io::direction direction) {
            io::operation operation(const_cast<void*>(buffer), length, offset, direction);

            io::request& request = operation.request();

            if (!request.park_device())
                return -EAGAIN;

            long result = file.submit(request);

            if (result == 0 && !request.complete())
                return -EAGAIN;

            request.acknowledge();

            return result;
        }
    } // namespace

    tmpfs_mount::tmpfs_mount() = default;

    tmpfs_mount::tmpfs_mount(u32 capacity, bool growable) : _growable(growable) {
        if (capacity <= tmpfs_default_entries) {
            _capacity = capacity;

            return;
        }

        const u32 chunks =
            (capacity - tmpfs_default_entries + chunk_entries - 1) / chunk_entries;

        for (u32 index = 0; index < chunks; ++index) {
            if (!append_chunk())
                return;
        }

        _capacity = capacity;
    }

    tmpfs_mount::~tmpfs_mount() {
        for (u32 index = 0; index < _chunk_count; ++index) {
            delete _chunks[index];
        }

        delete[] _chunks;
    }

    bool tmpfs_mount::append_chunk() {
        entry_chunk* chunk = new (std::nothrow) entry_chunk;
        if (chunk == nullptr)
            return false;

        entry_chunk** grown = new (std::nothrow) entry_chunk*[_chunk_count + 1];
        if (grown == nullptr) {
            delete chunk;

            return false;
        }

        for (u32 index = 0; index < _chunk_count; ++index) {
            grown[index] = _chunks[index];
        }

        grown[_chunk_count] = chunk;

        delete[] _chunks;

        _chunks = grown;

        ++_chunk_count;

        return true;
    }

    tmpfs_mount::entry* tmpfs_mount::allocate_entry_locked() {
        const u32 capacity = node_capacity();

        for (u32 i = 0; i < capacity; ++i) {
            entry& value = at(i);

            if (value.used)
                continue;

            value      = entry{};
            value.self = i + 1;

            return &value;
        }

        if (!_growable)
            return nullptr;

        // Growth continues until the u32 index space ends or an allocation
        // fails; there is no configured node ceiling.
        if (capacity > (~u32{0}) - chunk_entries)
            return nullptr;

        if (!append_chunk())
            return nullptr;

        _capacity = capacity + chunk_entries;

        entry& value = at(capacity);

        value      = entry{};
        value.self = capacity + 1;

        return &value;
    }

    mm::shptr<open_file> tmpfs_mount::open_sync(const char* path, u32 flags,
                                                long* error) {
        return open_node(path, flags, 0, nullptr, error);
    }

    mm::shptr<open_file> tmpfs_mount::open_verified_sync(const char* path, u32 flags,
                                                         u64 inode, long* error) {
        return open_node(path, flags, inode, nullptr, error);
    }

    mm::shptr<open_file>
    tmpfs_mount::open_creating_sync(const char* path, u32 flags,
                                    const creation_attributes& attributes, long* error) {
        return open_node(path, flags, 0, &attributes, error);
    }

    mm::shptr<open_file>
    tmpfs_mount::open_creating_verified_sync(const char* path, u32 flags, u64 inode,
                                             const creation_attributes& attributes,
                                             long*                      error) {
        return open_node(path, flags, inode, &attributes, error);
    }

    mm::shptr<open_file> tmpfs_mount::open_node(const char* path, u32 flags, u64 inode,
                                                const creation_attributes* attributes,
                                                long*                      error) {
        if (path == nullptr || path[0] != '/') {
            set_error(error, -EINVAL);

            return {};
        }

        // The create path below publishes regular files, so a directory-only
        // open that also requires creation can never be satisfied.
        if ((flags & (oflag_directory | oflag_creat)) ==
            (oflag_directory | oflag_creat)) {
            set_error(error, -EINVAL);

            return {};
        }

        mm::shptr<tmpfs_file> existing;

        {
            core::spinlock_guard guard(_namespace_lock);

            entry* found = lookup_locked(path);

            // The mount root is not a table entry; it is served by the VFS.
            if (found != nullptr && found != &root_locked()) {
                /* Permission selection is performed by the process/VFS ABI
                   boundary, where real/effective and supplementary credentials
                   are available.  Do not accidentally re-apply owner bits here. */
                if ((flags & oflag_creat) != 0 && (flags & oflag_excl) != 0) {
                    set_error(error, -EEXIST);

                    return {};
                }

                existing = found->target;
            }
        }

        if (existing) {
            if (inode != 0 && existing->inode() != inode) {
                set_error(error, -EAGAIN);

                return {};
            }

            return open_existing(existing, flags);
        }

        if ((flags & oflag_creat) == 0) {
            set_error(error, -ENOENT);

            return {};
        }

        const file_mode mode =
            attributes != nullptr
                ? file_mode(file_type::regular, attributes->permissions)
                : file_mode(file_type::regular, default_file_permissions);
        const uid_t uid = attributes != nullptr ? attributes->uid : uid_t{};
        const gid_t gid = attributes != nullptr ? attributes->gid : gid_t{};

        auto file = mm::shptr<tmpfs_file>(new tmpfs_file{tmpfs_initial_pages, mode});

        mm::phys_region* region = file ? file->memory_region() : nullptr;

        if (region == nullptr) {
            set_error(error, -ENOMEM);

            return {};
        }

        region->release_ref();

        if (attributes != nullptr)
            (void) file->chown(uid, gid);

        bool published = false;

        {
            core::spinlock_guard guard(_namespace_lock);

            /* Recheck after the allocation: creation remains one atomic
               namespace publication, without holding the lock over it. */
            entry* found = lookup_locked(path);

            if (found != nullptr && found != &root_locked()) {
                if (found->directory) {
                    set_error(error, -EISDIR);

                    return {};
                }

                if ((flags & oflag_creat) != 0 && (flags & oflag_excl) != 0) {
                    set_error(error, -EEXIST);

                    return {};
                }

                existing = found->target;
            }

            if (!existing) {
                char name[path_max]{};

                entry* parent = parent_of_locked(path, name, sizeof name);

                if (parent == nullptr || !parent->directory) {
                    set_error(error, -ENOENT);

                    return {};
                }

                if (!fits_locked(*parent, name)) {
                    set_error(error, -ENAMETOOLONG);

                    return {};
                }

                entry* slot = publish_locked(*parent, name);
                if (slot == nullptr) {
                    set_error(error, -ENOSPC);

                    return {};
                }

                slot->mode      = mode;
                slot->target    = file;
                slot->directory = false;
                published       = true;
            }
        }

        if (published)
            return mm::share<open_file>(file, flags);

        if (existing) {
            if (inode != 0 && existing->inode() != inode) {
                set_error(error, -EAGAIN);

                return {};
            }

            return open_existing(existing, flags);
        }

        set_error(error, -ENOSPC);

        return {};
    }

    mm::shptr<open_file> tmpfs_mount::open_existing(const mm::shptr<tmpfs_file>& node,
                                                    u32                          flags) {
        if (auto fifo = node->as_fifo()) {
            const u32  access    = flags & oflag_access;
            const bool read      = access != oflag_write;
            const bool write     = access != oflag_readonly;
            const u32  endpoints = (read ? pipe_read_endpoint_flag : 0u) |
                                  (write ? pipe_write_endpoint_flag : 0u);

            auto handle = mm::share<open_file>(node, flags | endpoints);

            if (handle)
                fifo->open_endpoint(read, write);

            return handle;
        }

        if ((flags & oflag_trunc) != 0 && (flags & (oflag_write | oflag_rdwr)) != 0)
            node->truncate_ready(0);

        return mm::share<open_file>(node, flags);
    }

    long tmpfs_mount::mkdir_sync(const char*                path,
                                 const creation_attributes& attributes) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        // The mount point is the tmpfs root.  From the VFS this is the
        // existing directory /tmp, so mkdir(/tmp) must have normal mkdir
        // semantics rather than looking like an invalid tmpfs pathname.
        if (string_equal(path, "/"))
            return -EEXIST;

        const file_mode node_mode(file_type::directory,
                                  attributes.permissions.chmod_mask());

        auto file = mm::shptr<tmpfs_file>(new tmpfs_file{0, node_mode});
        if (!file)
            return -ENOMEM;

        // The final owner is installed on the unpublished node, so the
        // publication below is the only moment the directory becomes visible
        // and no pathname operation can redirect the ownership afterwards.
        (void) file->chown(attributes.uid, attributes.gid);

        core::spinlock_guard guard(_namespace_lock);

        if (lookup_locked(path) != nullptr)
            return -EEXIST;

        char name[path_max]{};

        entry* parent = parent_of_locked(path, name, sizeof name);

        if (parent == nullptr || !parent->directory)
            return -ENOENT;

        if (!fits_locked(*parent, name))
            return -ENAMETOOLONG;

        entry* slot = publish_locked(*parent, name);
        if (slot == nullptr)
            return -ENOSPC;

        slot->directory = true;
        slot->mode      = node_mode;
        slot->target    = file;

        return 0;
    }

    long tmpfs_mount::mkfifo_sync(const char*                path,
                                  const creation_attributes& attributes) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        // The mount root is the existing directory /tmp, never a FIFO.
        if (string_equal(path, "/"))
            return -EEXIST;

        const file_mode node_mode(file_type::fifo, attributes.permissions.chmod_mask());

        auto file = mm::shptr<tmpfs_file>(new tmpfs_fifo{node_mode});
        if (!file)
            return -ENOMEM;

        // Applied while unpublished, exactly like the regular-file create
        // path in open_node().
        (void) file->chown(attributes.uid, attributes.gid);

        core::spinlock_guard guard(_namespace_lock);

        if (lookup_locked(path) != nullptr)
            return -EEXIST;

        char name[path_max]{};

        entry* parent = parent_of_locked(path, name, sizeof name);

        if (parent == nullptr || !parent->directory)
            return -ENOENT;

        if (!fits_locked(*parent, name))
            return -ENAMETOOLONG;

        entry* slot = publish_locked(*parent, name);
        if (slot == nullptr)
            return -ENOSPC;

        slot->directory = false;
        slot->mode      = node_mode;
        slot->target    = file;

        return 0;
    }

    long tmpfs_mount::symlink_sync(const char* target, const char* path,
                                   const creation_attributes& attributes) {
        if (target == nullptr || path == nullptr || path[0] != '/' || target[0] == '\0')
            return -EINVAL;

        u32 n = 0;

        while (target[n]) {
            if (n + 1 >= path_max)
                return -ENAMETOOLONG;

            ++n;
        }

        const file_mode node_mode(file_type::symlink,
                                  attributes.permissions.chmod_mask());

        auto file = mm::shptr<tmpfs_file>(new tmpfs_file{1, node_mode});
        if (!file)
            return -ENOMEM;

        // The link's own owner is installed while the node is unpublished, so
        // publication is the only moment it becomes visible and nothing can
        // redirect the ownership afterwards.  The target is never touched.
        (void) file->chown(attributes.uid, attributes.gid);

        if (immediate_io(*file, target, n, 0, io::direction::output) != (long) n)
            return -ENOSPC;

        core::spinlock_guard guard(_namespace_lock);

        if (lookup_locked(path) != nullptr)
            return -EEXIST;

        char name[path_max]{};

        entry* parent = parent_of_locked(path, name, sizeof name);

        if (parent == nullptr || !parent->directory)
            return -ENOENT;

        if (!fits_locked(*parent, name))
            return -ENAMETOOLONG;

        entry* slot = publish_locked(*parent, name);
        if (slot == nullptr)
            return -ENOSPC;

        slot->directory = false;
        slot->mode      = node_mode;
        slot->target    = file;

        return 0;
    }

    long tmpfs_mount::readlink_sync(const char* path, char* buffer, u32 capacity) const {
        if (!buffer || capacity == 0)
            return -EINVAL;

        mm::shptr<tmpfs_file> file;

        {
            core::spinlock_guard guard(_namespace_lock);

            const entry* found = lookup_locked(path);

            if (found == nullptr)
                return -ENOENT;

            if (!found->mode.is_symlink())
                return -EINVAL;

            file = found->target;
        }

        if (file)
            return immediate_io(*file, buffer, capacity, 0, io::direction::input);

        return -ENOENT;
    }

    long tmpfs_mount::read_directory_sync(const char* path, u64 index, char* name,
                                          u32 capacity, file_type* type, u64* inode) {
        if (path == nullptr || name == nullptr || type == nullptr || capacity == 0)
            return -EINVAL;

        core::spinlock_guard guard(_namespace_lock);

        entry* found = lookup_locked(path);

        if (found == nullptr || !found->directory)
            return -ENOTDIR;

        return read_directory_locked(*found, index, name, capacity, type, inode);
    }

    long tmpfs_mount::read_directory_node_sync(u64 inode, u64 index, char* name,
                                               u32 capacity, file_type* type,
                                               u64* out_inode) {
        if (name == nullptr || type == nullptr || capacity == 0)
            return -EINVAL;

        core::spinlock_guard guard(_namespace_lock);

        entry* found = inode == 0 ? &root_locked() : entry_for_inode_locked(inode);

        if (found == nullptr)
            return -ENOENT;

        if (!found->directory)
            return -ENOTDIR;

        return read_directory_locked(*found, index, name, capacity, type, out_inode);
    }

    long tmpfs_mount::read_directory_locked(entry& directory_entry, u64 index, char* name,
                                            u32 capacity, file_type* type, u64* inode) {
        u64 ordinal = 0;

        for (u32 current = directory_entry.first_child; current != no_node;
             current     = node(current).next_sibling) {
            entry& value = node(current);

            if (ordinal++ != index)
                continue;

            u32 length = 0;

            while (value.name[length] != '\0') {
                ++length;
            }

            if (length + 1 > capacity)
                return -ENAMETOOLONG;

            for (u32 i = 0; i <= length; ++i) {
                name[i] = value.name[i];
            }

            *type = value.directory
                        ? directory_dir
                        : (value.mode.is_symlink()
                               ? directory_lnk
                               : (value.mode.is_fifo() ? directory_fifo : directory_reg));

            mark_directory_accessed_locked(directory_entry);

            if (inode != nullptr)
                *inode = value.target ? value.target->inode() : 0;

            return 1;
        }

        return 0;
    }

    long tmpfs_mount::unlink_sync(const char* path, bool directory) {
        return unlink_node(path, directory, 0);
    }

    long tmpfs_mount::unlink_verified_sync(const char* path, bool directory, u64 inode) {
        return unlink_node(path, directory, inode);
    }

    long tmpfs_mount::unlink_node(const char* path, bool directory, u64 inode) {
        // The mount root already exists.  Report EEXIST so `mkdir -p` can
        // walk through a mounted directory such as /tmp.
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        if (string_equal(path, "/"))
            return -EEXIST;

        mm::shptr<tmpfs_file> file;

        {
            core::spinlock_guard guard(_namespace_lock);

            entry* found = lookup_locked(path);

            if (found == nullptr)
                return -ENOENT;

            if (inode != 0 && (!found->target || found->target->inode() != inode))
                return -EAGAIN;

            if (found->directory != directory)
                return directory ? -ENOTDIR : -EISDIR;

            if (directory && found->first_child != no_node)
                return -ENOTEMPTY;

            file = found->target;

            detach_locked(*found);

            *found = entry{};
        }

        if (file)
            file->drop_link();

        return 0;
    }

    long tmpfs_mount::rename_sync(const char* old_path, const char* new_path) {
        return rename_node(old_path, new_path, 0);
    }

    long tmpfs_mount::rename_verified_sync(const char* old_path, const char* new_path,
                                           u64 inode) {
        return rename_node(old_path, new_path, inode);
    }

    long tmpfs_mount::rename_node(const char* old_path, const char* new_path, u64 inode) {
        core::spinlock_guard guard(_namespace_lock);

        if (old_path == nullptr || new_path == nullptr || old_path[0] != '/' ||
            new_path[0] != '/')
            return -EINVAL;

        if (string_equal(old_path, "/"))
            return -EBUSY;

        char source_name[path_max]{};

        entry* source_parent =
            parent_of_locked(old_path, source_name, sizeof source_name);

        if (source_parent == nullptr || !source_parent->directory)
            return -ENOENT;

        entry* source = find_child(*source_parent, source_name);
        if (source == nullptr)
            return -ENOENT;

        if (inode != 0 && (!source->target || source->target->inode() != inode))
            return -EAGAIN;

        if (string_equal(old_path, new_path))
            return 0;

        char target_name[path_max]{};

        entry* target_parent =
            parent_of_locked(new_path, target_name, sizeof target_name);

        if (target_parent == nullptr || !target_parent->directory)
            return -ENOENT;

        // A directory cannot move inside itself.
        if (source->directory) {
            entry* walk = target_parent;

            while (true) {
                if (walk == source)
                    return -EINVAL;

                if (walk->parent == no_node)
                    break;

                walk = &node(walk->parent);
            }
        }

        entry* target = find_child(*target_parent, target_name);

        // Different spellings of the same pathname ("/a" and "//a") name the
        // same node: nothing to move.
        if (target == source)
            return 0;

        if (target != nullptr) {
            if (source->directory != target->directory)
                return source->directory ? -ENOTDIR : -EISDIR;

            if (target->directory && target->first_child != no_node)
                return -ENOTEMPTY;
        }

        if (!fits_locked(*target_parent, target_name))
            return -ENAMETOOLONG;

        // The whole subtree keeps its relative shape, so only its deepest
        // descendant can overflow the path limit.
        if (source->directory && source->first_child != no_node) {
            u32 deepest = 0;
            u32 extra   = 0;

            const entry* walk = source;

            while (true) {
                if (extra > deepest)
                    deepest = extra;

                if (walk->first_child != no_node) {
                    walk = &node(walk->first_child);
                    extra += 1 + text_length(walk->name);

                    continue;
                }

                while (walk != source && walk->next_sibling == no_node) {
                    extra -= 1 + text_length(walk->name);
                    walk = &node(walk->parent);
                }

                if (walk == source)
                    break;

                extra -= 1 + text_length(walk->name);
                walk = &node(walk->next_sibling);
                extra += 1 + text_length(walk->name);
            }

            if (path_length_locked(*target_parent) + 1 + text_length(target_name) +
                    deepest >=
                path_max)
                return -ENAMETOOLONG;
        }

        if (target != nullptr) {
            if (target->target)
                target->target->drop_link();

            detach_locked(*target);

            *target = entry{};
        }

        detach_locked(*source);

        u32 length = 0;

        while (target_name[length] != '\0' && length + 1 < path_max) {
            source->name[length] = target_name[length];

            ++length;
        }

        source->name[length] = '\0';

        attach_locked(*target_parent, *source);

        return 0;
    }

    long tmpfs_mount::link_sync(const char* old_path, const char* new_path) {
        core::spinlock_guard guard(_namespace_lock);

        if (old_path == nullptr || new_path == nullptr)
            return -EINVAL;

        entry* source = lookup_locked(old_path);
        if (source == nullptr)
            return -ENOENT;

        const file_type source_type =
            source->directory
                ? directory_dir
                : (source->mode.is_symlink()
                       ? directory_lnk
                       : (source->mode.is_fifo() ? directory_fifo : directory_reg));

        if (source_type != directory_reg && source_type != directory_lnk)
            return source_type == directory_dir ? -EPERM : -ENOENT;

        if (lookup_locked(new_path) != nullptr)
            return -EEXIST;

        char name[path_max]{};

        entry* parent = parent_of_locked(new_path, name, sizeof name);

        if (parent == nullptr || !parent->directory)
            return -ENOENT;

        if (!fits_locked(*parent, name))
            return -ENAMETOOLONG;

        entry* slot = publish_locked(*parent, name);
        if (slot == nullptr)
            return -ENOSPC;

        slot->directory = false;
        slot->mode      = source->mode;
        slot->target    = source->target;

        source->target->add_link();

        return 0;
    }

    fs::mount* tmpfs::mount(const char* source) const {
        u32 capacity = default_tmpfs_nodes();

        // An explicit nodes=<count> source is a hard budget; the default
        // mount grows as its workload needs it.
        const bool growable = source == nullptr || source[0] == '\0';

        if (!tmpfs_detail::source_capacity(source, capacity))
            return nullptr;

        auto* mounted = new tmpfs_mount{capacity, growable};

        // A budget above the inline table needs the heap table; report the
        // failed allocation instead of silently mounting with fewer nodes.
        if (!mounted->has_capacity(capacity)) {
            delete mounted;

            return nullptr;
        }

        return mounted;
    }
} // namespace astia::fs::filesystems
