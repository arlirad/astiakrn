#include <astia/api/errno.h>
#include <astia/api/termios.h>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/fs.hpp>
#include <astia/mm/share.hpp>
#include <astia/rcu/vector.hpp>
#include <astia/strings.hpp>

#include "device_registry.hpp"
#include "filesystems/initrd/initrd.hpp"
#include "filesystems/overlay/overlay.hpp"
#include "filesystems/tmpfs/tmpfs.hpp"
#include "path_service.hpp"
#include "unix_pathname.hpp"

void* operator new(astia::usz size, void* where) noexcept;

namespace astia::fs {
    namespace {
        inline constexpr u32 max_types  = 16;
        inline constexpr u32 max_mounts = 16;

        bool (*realtime_source)(u64& sec, u64& nsec) = nullptr;

        struct type_entry {
            const filesystem* type              = nullptr;
            u32               generation        = 0;
            u32               active_operations = 0;
            u32               mount_count       = 0;
        };

        // This policy is deliberately private to the registry.  The public
        // filesystem::mount ABI returns only a raw mount pointer, so cached
        // boot filesystems must not be mistaken for registry-owned objects.
        enum class mount_ownership : u8 {
            static_instance,
            registry_owned,
        };

        struct mount_entry {
            bool            used;
            char            target[path_max];
            mount*          instance;
            mount_ownership ownership;
            void (*destroy)(mount*);
            u32         active_operations;
            type_entry* owner;
            u32         owner_generation;
        };

        struct mount_snapshot_entry {
            bool used  = false;
            u32  index = 0;
            char target[path_max]{};
        };

        type_entry                        types[max_types];
        mount_entry                       mounts[max_mounts];
        rcu::vector<mount_snapshot_entry> mount_snapshot;
        core::spinlock                    mount_registry_lock;
        // Production keeps the fixed budget; test images raise it before the
        // filesystem init step mounts /tmp, so guest fixture suites do not
        // collide with each other's leftover trees.
        u32 tmpfs_default_nodes = max_nodes;

        // Lookup callers still take mount_registry_lock.  This is only a
        // hint: the generation makes the entry safe to reuse after an
        // unmount or a later mount fills the same slot.
        struct lookup_hint {
            char         path[path_max];
            mount_entry* entry;
            u64          generation;
        };

        lookup_hint mount_lookup_hint{};
        u64         mount_registry_generation;
        bool        ready;
        bool        bootstrapping;
        bool        early_mounts;

        u32 length_of(const char* value) {
            u32 n = 0;

            while (value != nullptr && value[n] != '\0') {
                ++n;
            }

            return n;
        }

        bool copy_path(char* dst, const char* src) {
            if (src == nullptr || src[0] != '/')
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

        long copy_path_bounded(char* dst, const char* src, u32 capacity) {
            if (dst == nullptr || src == nullptr || capacity == 0)
                return -EINVAL;

            u32 i = 0;

            for (; src[i] != '\0'; ++i) {
                if (i + 1 >= capacity)
                    return -ENAMETOOLONG;

                dst[i] = src[i];
            }

            dst[i] = '\0';

            return 0;
        }

        type_entry* find_type_locked(const char* name) {
            for (u32 i = 0; i < max_types; ++i) {
                if (types[i].type != nullptr && string_equal(types[i].type->name(), name))
                    return &types[i];
            }

            return nullptr;
        }

        class type_operation {
            public:
            explicit type_operation(const char* name) {
                core::spinlock_guard guard(mount_registry_lock);

                _entry = find_type_locked(name);
                if (_entry == nullptr)
                    return;

                ++_entry->active_operations;

                _instance = _entry->type;
            }

            explicit type_operation(type_entry* entry) {
                core::spinlock_guard guard(mount_registry_lock);

                if (entry == nullptr || entry->type == nullptr)
                    return;

                ++entry->active_operations;

                _entry    = entry;
                _instance = entry->type;
            }

            ~type_operation() {
                if (_entry == nullptr)
                    return;

                core::spinlock_guard guard(mount_registry_lock);

                --_entry->active_operations;
            }

            type_operation(const type_operation&)            = delete;
            type_operation& operator=(const type_operation&) = delete;

            explicit operator bool() const {
                return _entry != nullptr;
            }

            const filesystem* instance() const {
                return _instance;
            }

            type_entry* owner() const {
                return _entry;
            }

            private:
            type_entry*       _entry    = nullptr;
            const filesystem* _instance = nullptr;
        };

        bool path_matches(const char* target, const char* path) {
            if (string_equal(target, "/"))
                return path != nullptr && path[0] == '/';

            u32 i = 0;

            while (target[i] != '\0' && target[i] == path[i]) {
                ++i;
            }

            return target[i] == '\0' && (path[i] == '\0' || path[i] == '/');
        }

        /// True when `path` lies strictly below the directory `directory`;
        /// `start` receives the offset of the first component past the join.
        bool descendant_of(const char* directory, const char* path, u32& start) {
            const u32 length = length_of(directory);
            if (length == 0)
                return false;

            if (length == 1) {
                if (path[0] != '/' || path[1] == '\0')
                    return false;

                start = 1;

                return true;
            }

            for (u32 i = 0; i < length; ++i) {
                if (path[i] != directory[i])
                    return false;
            }

            if (path[length] != '/')
                return false;

            start = length + 1;

            return path[start] != '\0';
        }

        /// Join `prefix` with the component run `tail`.  Fails, leaving `out`
        /// untouched, when the result would not fit.
        bool join_prefix(char* out, u32 capacity, const char* prefix, const char* tail) {
            const u32 prefix_length = length_of(prefix);
            const u32 tail_length   = length_of(tail);
            const u32 separator     = prefix_length == 1 ? 0 : 1;

            if (prefix_length + separator + tail_length + 1 > capacity)
                return false;

            u32 at = 0;

            for (u32 i = 0; i < prefix_length; ++i) {
                out[at++] = prefix[i];
            }

            if (separator != 0)
                out[at++] = '/';

            for (u32 i = 0; i < tail_length; ++i) {
                out[at++] = tail[i];
            }

            out[at] = '\0';

            return true;
        }

        /// Enough to undo a rename of a directory that contains mounts: the
        /// slots that moved and the instances that occupied them.  A backend
        /// rename can still fail, so the caller restores exactly these entries.
        struct mount_rename_record {
            u32    indices[max_mounts]{};
            mount* instances[max_mounts]{};
            u32    count = 0;
        };

        // Callers serialize publication with mount_registry_lock (or run before
        // concurrency during init), so one bounded scratch copy is enough.
        mount_snapshot_entry mount_snapshot_scratch[max_mounts];
        char                 pivot_target_scratch[max_mounts][path_max];

        void publish_mount_snapshot_locked() {
            for (u32 i = 0; i < max_mounts; ++i) {
                mount_snapshot_scratch[i].used      = mounts[i].used;
                mount_snapshot_scratch[i].index     = i;
                mount_snapshot_scratch[i].target[0] = '\0';

                if (mount_snapshot_scratch[i].used)
                    copy_path(mount_snapshot_scratch[i].target, mounts[i].target);
            }

            rcu::vector<mount_snapshot_entry>::writer writer{mount_snapshot};

            (void) writer.assign(
                span<const mount_snapshot_entry>(mount_snapshot_scratch, max_mounts));
        }

        u32 find_mount_snapshot_index(const char* path) {
            u32 best        = max_mounts;
            u32 best_length = 0;

            rcu::vector<mount_snapshot_entry>::reader snapshot{mount_snapshot};

            for (usz i = 0; i < snapshot.size(); ++i) {
                const auto& candidate = snapshot[i];

                if (!candidate.used || !path_matches(candidate.target, path))
                    continue;

                const u32 length = length_of(candidate.target);

                if (best == max_mounts || length > best_length) {
                    best        = candidate.index;
                    best_length = length;
                }
            }

            return best;
        }

        mount_entry* find_mount_locked(const char* path) {
            mount_entry* best = nullptr;

            u32 best_len = 0;

            {
                rcu::vector<mount_snapshot_entry>::reader snapshot{mount_snapshot};

                for (usz i = 0; i < snapshot.size(); ++i) {
                    const auto& candidate = snapshot[i];

                    if (!candidate.used || !path_matches(candidate.target, path))
                        continue;

                    u32 length = length_of(candidate.target);

                    if (best == nullptr || length > best_len) {
                        best     = candidate.index < max_mounts ? &mounts[candidate.index]
                                                                : nullptr;
                        best_len = length;
                    }
                }
            }

            if (best != nullptr && best->used && best->instance != nullptr &&
                path_matches(best->target, path))
                return best;

            // The snapshot is only an optimization.  A failed publication or
            // a stale slot is handled by the authoritative registry scan.
            if (mount_lookup_hint.generation == mount_registry_generation &&
                mount_lookup_hint.entry != nullptr && mount_lookup_hint.entry->used &&
                mount_lookup_hint.entry->instance != nullptr &&
                string_equal(mount_lookup_hint.path, path))
                return mount_lookup_hint.entry;

            best     = nullptr;
            best_len = 0;

            for (u32 i = 0; i < max_mounts; ++i) {
                if (!mounts[i].used || !path_matches(mounts[i].target, path))
                    continue;

                u32 length = 0;

                while (mounts[i].target[length] != '\0') {
                    ++length;
                }

                if (best == nullptr || length > best_len) {
                    best     = &mounts[i];
                    best_len = length;
                }
            }

            // Do not retain a caller-owned path.  Overlong paths are not
            // cacheable, but remain fully handled by the normal scan.
            if (copy_path(mount_lookup_hint.path, path)) {
                mount_lookup_hint.entry      = best;
                mount_lookup_hint.generation = mount_registry_generation;
            }

            return best;
        }

        /// Move every mount target strictly below `old_prefix` to the same
        /// relative place below `new_prefix`, in one pass under the registry
        /// lock.  Refuses a move whose new target is already another mount's
        /// target.  On success `record` names exactly the entries that moved.
        long rename_mount_targets_locked(const char* old_prefix, const char* new_prefix,
                                         mount_rename_record* record) {
            record->count = 0;

            char joined[path_max]{};

            for (u32 i = 0; i < max_mounts; ++i) {
                if (!mounts[i].used)
                    continue;

                u32 start = 0;

                if (!descendant_of(old_prefix, mounts[i].target, start))
                    continue;

                if (!join_prefix(joined, sizeof joined, new_prefix,
                                 mounts[i].target + start))
                    return -ENAMETOOLONG;

                for (u32 j = 0; j < max_mounts; ++j) {
                    if (j == i || !mounts[j].used)
                        continue;

                    u32 other_start = 0;

                    if (descendant_of(old_prefix, mounts[j].target, other_start))
                        continue;

                    if (string_equal(mounts[j].target, joined))
                        return -EEXIST;
                }
            }

            for (u32 i = 0; i < max_mounts; ++i) {
                if (!mounts[i].used)
                    continue;

                u32 start = 0;

                if (!descendant_of(old_prefix, mounts[i].target, start))
                    continue;

                if (!join_prefix(joined, sizeof joined, new_prefix,
                                 mounts[i].target + start))
                    return -ENAMETOOLONG;

                if (!copy_path(mounts[i].target, joined))
                    return -ENAMETOOLONG;

                record->indices[record->count]   = i;
                record->instances[record->count] = mounts[i].instance;

                ++record->count;
            }

            if (record->count != 0) {
                ++mount_registry_generation;
                publish_mount_snapshot_locked();
            }

            return 0;
        }

        /// Undo rename_mount_targets_locked() by identity: only recorded slots
        /// that still hold the recorded instance and still sit below
        /// `new_prefix` are moved back.
        void restore_mount_targets(const char* new_prefix, const char* old_prefix,
                                   const mount_rename_record& record) {
            if (record.count == 0)
                return;

            core::spinlock_guard guard(mount_registry_lock);

            bool restored = false;

            for (u32 i = 0; i < record.count; ++i) {
                mount_entry& entry = mounts[record.indices[i]];

                if (!entry.used || entry.instance != record.instances[i])
                    continue;

                u32 start = 0;

                if (!descendant_of(new_prefix, entry.target, start))
                    continue;

                char joined[path_max]{};

                if (!join_prefix(joined, sizeof joined, old_prefix, entry.target + start))
                    continue;

                if (!copy_path(entry.target, joined))
                    continue;

                restored = true;
            }

            if (restored) {
                ++mount_registry_generation;
                publish_mount_snapshot_locked();
            }
        }

        class mount_operation {
            public:
            explicit mount_operation(const char* path) {
                const u32 snapshot_index = find_mount_snapshot_index(path);

                core::spinlock_guard guard(mount_registry_lock);

                _entry = snapshot_index < max_mounts && mounts[snapshot_index].used &&
                                 mounts[snapshot_index].instance != nullptr &&
                                 path_matches(mounts[snapshot_index].target, path)
                             ? &mounts[snapshot_index]
                             : find_mount_locked(path);

                if (_entry == nullptr || !_entry->used || _entry->instance == nullptr) {
                    _entry = nullptr;

                    return;
                }

                ++_entry->active_operations;

                _instance = _entry->instance;
            }

            ~mount_operation() {
                if (_entry == nullptr)
                    return;

                core::spinlock_guard guard(mount_registry_lock);

                --_entry->active_operations;
            }

            mount_operation(const mount_operation&)            = delete;
            mount_operation& operator=(const mount_operation&) = delete;

            explicit operator bool() const {
                return _entry != nullptr;
            }

            mount_entry* entry() const {
                return _entry;
            }

            mount* instance() const {
                return _instance;
            }

            private:
            mount_entry* _entry    = nullptr;
            mount*       _instance = nullptr;
        };

        const char* relative_path(const mount_entry& entry, const char* path) {
            if (string_equal(entry.target, "/"))
                return path;

            const char* relative = path;

            while (*relative != '\0' && *relative == entry.target[relative - path]) {
                ++relative;
            }

            return *relative == '\0' ? "/" : relative;
        }

        /// Stable identity for filesystems that cannot describe a node.
        /// FNV-1a over the mount and canonical path keeps two names apart;
        /// the top bit keeps the result clear of real inode numbers.
        u64 synthetic_inode(u32 device, const char* canonical) {
            constexpr u64 offset_basis = 0xcbf29ce484222325ull;
            constexpr u64 prime        = 0x100000001b3ull;

            u64 hash = (offset_basis ^ device) * prime;

            for (const char* cursor = canonical; *cursor != '\0'; ++cursor) {
                hash = (hash ^ static_cast<u8>(*cursor)) * prime;
            }

            return hash | (u64{1} << 63);
        }

        filesystems::tmpfs tmpfs_type_instance;
    } // namespace

    u32 detail::allocate_mount_device() {
        static u32 next = 1;

        return astia::atomic_ref<u32>(next).fetch_add(1u, astia::memory_order::relaxed);
    }

    void set_realtime_source(bool (*source)(u64& sec, u64& nsec)) {
        realtime_source = source;
    }

    bool realtime_now(u64& sec, u64& nsec) {
        return realtime_source != nullptr && realtime_source(sec, nsec);
    }

    u32 default_tmpfs_nodes() {
        return tmpfs_default_nodes;
    }

    void set_default_tmpfs_nodes(u32 nodes) {
        tmpfs_default_nodes = nodes == 0                ? max_nodes
                              : nodes > max_nodes_limit ? max_nodes_limit
                                                        : nodes;
    }

    bool init(bool mount_tmp) {
        for (u32 i = 0; i < max_types; ++i) {
            types[i] = type_entry{};
        }

        for (u32 i = 0; i < max_mounts; ++i) {
            mounts[i] = mount_entry{};
        }

        publish_mount_snapshot_locked();

        mount_lookup_hint         = lookup_hint{};
        mount_registry_generation = 0;
        ready                     = true;
        bootstrapping             = true;
        early_mounts              = true;

        reset_device_registry();

        const bool ok = register_type(&filesystems::initrd_type()) == 0 &&
                        register_type(&filesystems::overlay_type()) == 0 &&
                        register_type(&tmpfs_type_instance) == 0 &&
                        (!mount_tmp || mount_type("tmpfs", "/tmp") == 0);

        bootstrapping = false;

        return ok;
    }

    void seal_boot_mounts() {
        astia::atomic_ref<bool>(early_mounts).store(false, astia::memory_order::release);
    }

    long register_type(const filesystem* type) {
        filesystem_registration registration;

        return register_type(type, registration);
    }

    long register_type(const filesystem* type, filesystem_registration& registration) {
        if (!ready || type == nullptr || type->name() == nullptr || registration.valid())
            return -EINVAL;

        core::spinlock_guard guard(mount_registry_lock);
        const char*          name = type->name();

        for (u32 i = 0; i < max_types; ++i) {
            if (types[i].type != nullptr && string_equal(types[i].type->name(), name))
                return -EEXIST;
        }

        for (u32 i = 0; i < max_types; ++i) {
            type_entry& entry = types[i];

            if (entry.type != nullptr)
                continue;

            entry.type       = type;
            entry.generation = entry.generation + 1 == 0 ? 1 : entry.generation + 1;
            entry.active_operations = 0;
            entry.mount_count       = 0;
            registration            = {i, entry.generation};

            return 0;
        }

        return -ENFILE;
    }

    long unregister_type(filesystem_registration& registration) {
        if (!registration.valid() || registration.slot >= max_types)
            return -EINVAL;

        core::spinlock_guard guard(mount_registry_lock);

        type_entry& entry = types[registration.slot];

        if (entry.type == nullptr || entry.generation != registration.generation)
            return -ENOENT;

        if (entry.active_operations != 0 || entry.mount_count != 0)
            return -EBUSY;

        entry.type              = nullptr;
        entry.active_operations = 0;
        entry.mount_count       = 0;
        registration            = filesystem_registration{};

        return 0;
    }

    long unregister_type(const filesystem* type) {
        if (type == nullptr)
            return -EINVAL;

        core::spinlock_guard guard(mount_registry_lock);
        type_entry*          entry = nullptr;

        for (u32 i = 0; i < max_types; ++i) {
            if (types[i].type == type) {
                entry = &types[i];

                break;
            }
        }

        if (entry == nullptr)
            return -ENOENT;

        if (entry->active_operations != 0 || entry->mount_count != 0)
            return -EBUSY;

        entry->type              = nullptr;
        entry->active_operations = 0;
        entry->mount_count       = 0;

        return 0;
    }

    long pivot_root_type(const char* new_root, const char* put_old) {
        if (!ready || new_root == nullptr || put_old == nullptr)
            return -EINVAL;

        if (new_root[0] != '/' || put_old[0] != '/')
            return -EINVAL;

        const u32 root_length = length_of(new_root);
        if (root_length <= 1)
            return -EINVAL;

        bool prefix_matches = true;

        for (u32 i = 0; i < root_length; ++i) {
            if (put_old[i] != new_root[i]) {
                prefix_matches = false;

                break;
            }
        }

        if (!prefix_matches || put_old[root_length] != '/' ||
            put_old[root_length + 1] == '\0')
            return -EINVAL;

        // Both directories must exist before anything moves: put_old becomes
        // the old root's new home inside the new root.
        if (node_type_sync(new_root) != directory_dir ||
            node_type_sync(put_old) != directory_dir)
            return -ENOENT;

        const char* suffix = put_old + root_length;

        core::spinlock_guard registry_guard(mount_registry_lock);

        mount_entry* new_root_entry = nullptr;

        for (u32 i = 0; i < max_mounts; ++i) {
            if (mounts[i].used && string_equal(mounts[i].target, new_root)) {
                new_root_entry = &mounts[i];

                break;
            }
        }

        if (new_root_entry == nullptr)
            return -EINVAL;

        for (u32 i = 0; i < max_mounts; ++i) {
            if (!mounts[i].used) {
                pivot_target_scratch[i][0] = '\0';

                continue;
            }

            const char* target = mounts[i].target;

            if (&mounts[i] == new_root_entry) {
                if (!copy_path(pivot_target_scratch[i], "/"))
                    return -ENAMETOOLONG;

                continue;
            }

            bool inside_new_root = true;

            for (u32 j = 0; j < root_length; ++j) {
                if (target[j] != new_root[j]) {
                    inside_new_root = false;

                    break;
                }
            }

            if (inside_new_root && target[root_length] == '/') {
                if (!copy_path(pivot_target_scratch[i], target + root_length))
                    return -ENAMETOOLONG;

                continue;
            }

            if (string_equal(target, "/")) {
                if (!copy_path(pivot_target_scratch[i], suffix))
                    return -ENAMETOOLONG;

                continue;
            }

            const u32 suffix_length = length_of(suffix);
            const u32 target_length = length_of(target);

            if (suffix_length + target_length >= path_max)
                return -ENAMETOOLONG;

            for (u32 j = 0; j < suffix_length; ++j) {
                pivot_target_scratch[i][j] = suffix[j];
            }

            for (u32 j = 0; j <= target_length; ++j) {
                pivot_target_scratch[i][suffix_length + j] = target[j];
            }
        }

        // The rebase must not leave two mounts on the same path.
        for (u32 i = 0; i < max_mounts; ++i) {
            if (!mounts[i].used)
                continue;

            for (u32 j = i + 1; j < max_mounts; ++j) {
                if (mounts[j].used &&
                    string_equal(pivot_target_scratch[i], pivot_target_scratch[j]))
                    return -EBUSY;
            }
        }

        for (u32 i = 0; i < max_mounts; ++i) {
            if (mounts[i].used && !copy_path(mounts[i].target, pivot_target_scratch[i]))
                return -ENAMETOOLONG;
        }

        ++mount_registry_generation;
        publish_mount_snapshot_locked();

        mount_lookup_hint = {};

        return 0;
    }

    long mount_type(const char* type_name, const char* target, const char* source) {
        if (!ready || type_name == nullptr || target == nullptr || target[0] != '/')
            return -EINVAL;

        char checked_target[path_max]{};

        if (bootstrapping ||
            astia::atomic_ref<bool>(early_mounts).load(astia::memory_order::acquire)) {
            // The early window skips the existence check, not path
            // normalisation: "/tmp/." must still collide with "/tmp".
            const long resolve_rc =
                resolve_path_sync(target, checked_target, sizeof checked_target, false);

            if (resolve_rc < 0 && !copy_path(checked_target, target))
                return -ENAMETOOLONG;
        }
        else if (string_equal(target, "/")) {
            checked_target[0] = '/';
            checked_target[1] = '\0';
        }
        else {
            long rc =
                resolve_path_sync(target, checked_target, sizeof checked_target, false);
            if (rc < 0) {
                if (!copy_path(checked_target, target))
                    return rc;

                bool known_mountpoint = false;

                {
                    core::spinlock_guard registry_guard(mount_registry_lock);

                    for (u32 i = 0; i < max_mounts; ++i) {
                        if (string_equal(mounts[i].target, checked_target))
                            known_mountpoint = true;
                    }
                }

                if (!known_mountpoint)
                    return rc;
            }
            else if (node_type_sync(checked_target) != directory_dir) {
                bool known_mountpoint = false;

                {
                    core::spinlock_guard registry_guard(mount_registry_lock);

                    for (u32 i = 0; i < max_mounts; ++i) {
                        if (string_equal(mounts[i].target, checked_target))
                            known_mountpoint = true;
                    }
                }

                if (!known_mountpoint)
                    return node_type_sync(checked_target) == directory_unknown ? -ENOENT
                                                                               : -ENOTDIR;
            }
        }

        type_operation type_operation_guard(type_name);

        if (!type_operation_guard)
            return -ENODEV;

        const filesystem* type = type_operation_guard.instance();

        // Mount factories may allocate and initialize an entire filesystem.
        // Do that before taking the registry lock; publication below is the
        // only part that needs to be serialized.  The duplicate and capacity
        // checks are repeated there because another mount may be published
        // while the factory is running.
        mount* instance = type->mount(source);
        if (instance == nullptr)
            return -ENOMEM;

        // The filesystem() ABI deliberately returns only a mount pointer.  The
        // registry keeps the ownership policy private: tmpfs mounts are
        // registry-owned, while initrd and devfs are cached for the lifetime
        // of their filesystem
        // type.  They therefore use the explicit static marker too: the
        // registry cannot destroy an initrd without first clearing the
        // filesystem's cached pointer, and the public ABI has no teardown
        // hook for doing that safely.
        const mount_ownership ownership = type->owns_mount()
                                              ? mount_ownership::registry_owned
                                              : mount_ownership::static_instance;

        bool published     = false;
        long publish_error = -ENFILE;

        {
            core::spinlock_guard registry_guard(mount_registry_lock);

            for (u32 i = 0; i < max_mounts; ++i) {
                if (mounts[i].used && string_equal(mounts[i].target, checked_target)) {
                    publish_error = -EEXIST;

                    break;
                }
            }

            if (publish_error == -ENFILE) {
                u32 free_slot = max_mounts;

                for (u32 i = 0; i < max_mounts; ++i) {
                    if (!mounts[i].used) {
                        free_slot = i;

                        break;
                    }
                }

                if (free_slot != max_mounts &&
                    copy_path(mounts[free_slot].target, checked_target)) {
                    mounts[free_slot].used              = true;
                    mounts[free_slot].instance          = instance;
                    mounts[free_slot].ownership         = ownership;
                    mounts[free_slot].destroy           = nullptr;
                    mounts[free_slot].active_operations = 0;
                    mounts[free_slot].owner             = type_operation_guard.owner();
                    mounts[free_slot].owner_generation =
                        type_operation_guard.owner()->generation;

                    ++type_operation_guard.owner()->mount_count;
                    ++mount_registry_generation;
                    publish_mount_snapshot_locked();

                    published = true;
                }
            }
        }

        if (!published) {
            if (ownership == mount_ownership::registry_owned)
                type->destroy_mount(instance);

            return publish_error;
        }

        return 0;
    }

    long unmount_type(const char* target) {
        char checked_target[path_max]{};

        if (target == nullptr)
            return -EFAULT;

        if (string_equal(target, "/"))
            return -EBUSY;

        long resolve_result =
            resolve_path_sync(target, checked_target, sizeof checked_target, false);
        if (resolve_result < 0)
            return resolve_result;

        if (string_equal(checked_target, "/"))
            return -EBUSY;

        mount*            instance  = nullptr;
        mount_ownership   ownership = mount_ownership::static_instance;
        const filesystem* destroyer = nullptr;
        type_entry*       owner     = nullptr;

        bool owner_operation = false;

        {
            core::spinlock_guard registry_guard(mount_registry_lock);
            mount_entry*         selected = nullptr;

            for (u32 i = 0; i < max_mounts; ++i) {
                if (mounts[i].used && string_equal(mounts[i].target, checked_target)) {
                    selected = &mounts[i];

                    break;
                }
            }

            if (selected == nullptr)
                return -ENOENT;

            if (selected->active_operations != 0 || selected->instance->open_count() != 0)
                return -EBUSY;

            for (u32 i = 0; i < max_mounts; ++i) {
                if (!mounts[i].used || &mounts[i] == selected)
                    continue;

                if (path_matches(checked_target, mounts[i].target))
                    return -EBUSY;
            }

            instance  = selected->instance;
            ownership = selected->ownership;
            owner     = selected->owner;
            destroyer = owner != nullptr ? owner->type : nullptr;

            if (owner != nullptr && owner->generation == selected->owner_generation) {
                ++owner->active_operations;

                if (owner->mount_count != 0)
                    --owner->mount_count;

                owner_operation = true;
            }

            selected->used             = false;
            selected->instance         = nullptr;
            selected->ownership        = mount_ownership::static_instance;
            selected->destroy          = nullptr;
            selected->owner            = nullptr;
            selected->owner_generation = 0;

            ++mount_registry_generation;
            publish_mount_snapshot_locked();
        }

        // Only registry-owned factories may be destroyed here.  Cached devfs
        // has a null callback and remains in its static storage.
        if (ownership == mount_ownership::registry_owned && destroyer != nullptr)
            destroyer->destroy_mount(instance);

        if (owner_operation) {
            core::spinlock_guard registry_guard(mount_registry_lock);

            --owner->active_operations;
        }

        return 0;
    }

    mount* retain_mount_for_unix_path(const char* canonical) {
        if (!canonical)
            return nullptr;

        core::spinlock_guard guard(mount_registry_lock);
        mount_entry*         entry = find_mount_locked(canonical);

        if (!entry || !entry->used || !entry->instance)
            return nullptr;

        entry->instance->retain_open();

        return entry->instance;
    }

    void release_mount_reference(mount* owner) {
        if (owner)
            owner->release_open();
    }

    namespace {
        // Every open_file owns one reference on its backing file.  A unix_file
        // starts with one reference for the handle its factory returns, so a
        // second handle taken on a bound endpoint must take another one.
        // Without this increment, closing the second handle would drop the
        // first handle's reference and unregister the binding.  Metadata
        // queries never reach here: they must not open a socket endpoint.
        mm::shptr<open_file> open_unix_endpoint(const mm::shptr<file>& endpoint,
                                                u32                    flags) {
            endpoint->duplicate(flags);

            auto result = mm::share<open_file>(endpoint, flags);
            if (!result)
                endpoint->close(flags);

            return result;
        }

        mm::shptr<open_file> open_resolved(const char* path, u32 flags,
                                           const creation_attributes* attributes,
                                           long*                      error) {
            char resolved[path_max]{};

            if (resolve_path_sync(path, resolved, sizeof resolved, true) < 0)
                return {};

            const long directory_error = directory_open_error(node_mode(resolved), flags);
            if (directory_error != 0) {
                if (error != nullptr)
                    *error = directory_error;

                return {};
            }

            mount_operation operation(resolved);

            if (!operation)
                return {};

            mm::shptr<file> unix_endpoint;

            if (lookup_unix_path(resolved, unix_endpoint) == 0) {
                auto result = open_unix_endpoint(unix_endpoint, flags);
                if (result) {
                    result->set_path(resolved);
                    result->attach_mount(operation.instance());
                }

                return result;
            }

            const char* relative = relative_path(*operation.entry(), resolved);

            auto result = attributes != nullptr
                              ? operation.instance()->open_creating_sync(
                                    relative, flags, *attributes, error)
                              : operation.instance()->open_sync(relative, flags, error);
            if (result) {
                result->set_path(resolved);
                result->attach_mount(operation.instance());
            }

            return result;
        }
    } // namespace

    mm::shptr<open_file> open_path_sync(const char* path, u32 flags, long* error) {
        return open_resolved(path, flags, nullptr, error);
    }

    mm::shptr<open_file> open_creating_sync(const char* path, u32 flags,
                                            const creation_attributes& attributes,
                                            long*                      error) {
        return open_resolved(path, flags, &attributes, error);
    }

    mm::shptr<open_file> open(const char* path, u32 flags, long* error) {
        return open_path_sync(path, flags, error);
    }

    mm::shptr<open_file> open_verified_sync(const char* path, u32 flags,
                                            const node_identity& expected, long* error) {
        if (path == nullptr || path[0] != '/') {
            if (error != nullptr)
                *error = -EINVAL;

            return {};
        }

        mount_operation operation(path);

        if (!operation) {
            if (error != nullptr)
                *error = -ENOENT;

            return {};
        }

        if (expected.device != 0 && operation.instance()->device() != expected.device) {
            if (error != nullptr)
                *error = -EAGAIN;

            return {};
        }

        mm::shptr<file> unix_endpoint;

        if (lookup_unix_path(path, unix_endpoint) == 0) {
            auto result = open_unix_endpoint(unix_endpoint, flags);
            if (result) {
                result->set_path(path);
                result->attach_mount(operation.instance());
            }
            else if (error != nullptr) {
                *error = -ENOMEM;
            }

            return result;
        }

        auto result = operation.instance()->open_verified_sync(
            relative_path(*operation.entry(), path), flags, expected.inode, error);
        if (result) {
            result->set_path(path);
            result->attach_mount(operation.instance());
        }
        else if (error != nullptr && *error == 0) {
            *error = -ENOENT;
        }

        return result;
    }

    mm::shptr<open_file>
    open_creating_verified_sync(const char* path, u32 flags,
                                const node_identity&       expected,
                                const creation_attributes& attributes, long* error) {
        if (path == nullptr || path[0] != '/') {
            if (error != nullptr)
                *error = -EINVAL;

            return {};
        }

        mount_operation operation(path);

        if (!operation) {
            if (error != nullptr)
                *error = -ENOENT;

            return {};
        }

        if (expected.device != 0 && operation.instance()->device() != expected.device) {
            if (error != nullptr)
                *error = -EAGAIN;

            return {};
        }

        mm::shptr<file> unix_endpoint;

        if (lookup_unix_path(path, unix_endpoint) == 0) {
            auto result = open_unix_endpoint(unix_endpoint, flags);
            if (result) {
                result->set_path(path);
                result->attach_mount(operation.instance());
            }
            else if (error != nullptr) {
                *error = -ENOMEM;
            }

            return result;
        }

        auto result = operation.instance()->open_creating_verified_sync(
            relative_path(*operation.entry(), path), flags, expected.inode, attributes,
            error);
        if (result) {
            result->set_path(path);
            result->attach_mount(operation.instance());
        }
        else if (error != nullptr && *error == 0) {
            *error = -EIO;
        }

        return result;
    }

    mm::shptr<open_file> open_directory_verified_sync(const char*          path,
                                                      const node_identity& expected,
                                                      long*                error) {
        if (path == nullptr || path[0] != '/') {
            if (error != nullptr)
                *error = -EINVAL;

            return {};
        }

        const file_type initial_type = node_type_sync(path);
        if (initial_type != directory_dir) {
            if (error != nullptr)
                *error = initial_type == directory_unknown ? -ENOENT : -ENOTDIR;

            return {};
        }

        mount_operation operation(path);

        if (!operation) {
            if (error != nullptr)
                *error = -ENOENT;

            return {};
        }

        if (expected.device != 0 && operation.instance()->device() != expected.device) {
            if (error != nullptr)
                *error = -EAGAIN;

            return {};
        }

        auto result = operation.instance()->open_verified_sync(
            relative_path(*operation.entry(), path), ASTIA_AIO_O_DIRECTORY,
            expected.inode, error);
        if (!result) {
            if (error != nullptr && *error != 0 && *error != -ENOENT)
                return {};

            const node_identity current = node_identity_of_sync(path);

            if (expected.device != 0 && current.device != expected.device) {
                if (error != nullptr)
                    *error = -EAGAIN;

                return {};
            }

            if (expected.inode != 0 && current.inode != expected.inode) {
                if (error != nullptr)
                    *error = -EAGAIN;

                return {};
            }

            const file_type current_type = node_type_sync(path);
            if (current_type != directory_dir) {
                if (error != nullptr)
                    *error = current_type == directory_unknown ? -ENOENT : -ENOTDIR;

                return {};
            }

            result = mm::share<open_file>(path, node_mode(path));

            if (!result && error != nullptr)
                *error = -ENOMEM;
        }

        if (result) {
            if (error != nullptr)
                *error = 0;

            result->set_path(path);
            result->attach_mount(operation.instance());
        }

        return result;
    }

    bool read_only_path(const char* path) {
        if (path == nullptr || path[0] != '/')
            return false;

        mount_operation operation(path);

        return operation && operation.instance()->read_only();
    }

    mm::shptr<open_file> open_directory(const char* path) {
        char resolved[path_max]{};
        long rc = resolve_path_sync(path, resolved, sizeof resolved, true);

        if (rc < 0 || node_type_sync(resolved) != directory_dir)
            return {};

        mount_operation operation(resolved);

        if (!operation)
            return {};

        auto result = operation.instance()->open_sync(
            relative_path(*operation.entry(), resolved), ASTIA_AIO_O_DIRECTORY);
        if (!result)
            result = mm::share<open_file>(resolved, node_mode(resolved));

        if (result)
            result->set_path(resolved);

        if (result)
            result->attach_mount(operation.instance());

        return result;
    }

    long read_directory_sync(const char* path, u64 index, char* name, u32 capacity,
                             file_type* type, u64* inode) {
        if (path == nullptr || name == nullptr || type == nullptr || capacity == 0)
            return -EINVAL;

        char resolved[path_max]{};
        long rc = resolve_path_sync(path, resolved, sizeof resolved, true);
        if (rc < 0)
            return rc;

        mount_operation operation(resolved);

        if (!operation)
            return -ENOENT;

        const char* relative = relative_path(*operation.entry(), resolved);

        rc = operation.instance()->read_directory_sync(relative, index, name, capacity,
                                                       type, inode);

        if (rc > 0 || rc == -ENAMETOOLONG)
            return rc;

        if (rc < 0)
            return rc;

        u64 base = 0;

        while (true) {
            rc = operation.instance()->read_directory_sync(relative, base, name, capacity,
                                                           type, nullptr);
            if (rc > 0) {
                ++base;
                continue;
            }

            if (rc == -ENAMETOOLONG)
                return rc;

            if (rc < 0)
                return rc;

            break;
        }

        return read_unix_directory(resolved, operation.instance(), index - base,
                                   astia::span<char>(name, capacity), type, inode);
    }

    long read_directory_sync(const mm::shptr<open_file>& directory, u64 index, char* name,
                             u32 capacity, file_type* type, u64* inode) {
        if (!directory)
            return -EBADF;

        if (name == nullptr || type == nullptr || capacity == 0)
            return -EINVAL;

        if (!directory->mode().is_directory())
            return -ENOTDIR;

        mount*     owner  = directory->mount_owner();
        const auto parent = directory->parent();

        const u64 node = parent ? parent->inode() : 0;

        if (owner != nullptr && node != 0)
            return owner->read_directory_node_sync(node, index, name, capacity, type,
                                                   inode);

        char path[path_max]{};

        const long path_rc = directory_path(*directory, path, sizeof path);
        if (path_rc < 0)
            return path_rc;

        return read_directory_sync(path, index, name, capacity, type, inode);
    }

    long make_directory_sync(const char* path, const creation_attributes& attributes) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        char resolved[path_max]{};
        long rc = resolve_path_sync(path, resolved, sizeof resolved, false);
        if (rc < 0)
            return rc;

        mount_operation operation(resolved);

        if (!operation)
            return -ENOENT;

        if (operation.instance()->read_only())
            return -EROFS;

        return operation.instance()->mkdir_sync(
            relative_path(*operation.entry(), resolved), attributes);
    }

    long make_fifo_sync(const char* path, const creation_attributes& attributes) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        char resolved[path_max]{};
        long rc = resolve_path_sync(path, resolved, sizeof resolved, false);
        if (rc < 0)
            return rc;

        mount_operation operation(resolved);

        if (!operation)
            return -ENOENT;

        if (operation.instance()->read_only())
            return -EROFS;

        return operation.instance()->mkfifo_sync(
            relative_path(*operation.entry(), resolved), attributes);
    }

    namespace {
        long remove_resolved(const char* path, bool directory,
                             const node_identity* expected) {
            if (path == nullptr || path[0] != '/')
                return -EINVAL;

            char resolved[path_max]{};
            long rc = resolve_path_sync(path, resolved, sizeof resolved, false);
            if (rc < 0)
                return rc;

            mount_operation operation(resolved);

            if (!operation)
                return -ENOENT;

            if (operation.instance()->read_only())
                return -EROFS;

            if (expected != nullptr && expected->device != 0 &&
                operation.instance()->device() != expected->device)
                return -EAGAIN;

            long unix_rc = remove_unix_path(resolved, operation.instance(), directory);
            if (unix_rc != 0)
                return unix_rc > 0 ? 0 : unix_rc;

            const char* relative = relative_path(*operation.entry(), resolved);

            if (expected == nullptr)
                return operation.instance()->unlink_sync(relative, directory);

            return operation.instance()->unlink_verified_sync(relative, directory,
                                                              expected->inode);
        }
    } // namespace

    long remove_path_sync(const char* path, bool directory) {
        return remove_resolved(path, directory, nullptr);
    }

    long remove_path_verified_sync(const char* path, bool directory,
                                   const node_identity& expected) {
        return remove_resolved(path, directory, &expected);
    }

    namespace {
        long rename_resolved(const char* old_path, const char* new_path,
                             const node_identity* expected) {
            if (old_path == nullptr || new_path == nullptr || old_path[0] != '/' ||
                new_path[0] != '/')
                return -EINVAL;

            mount_operation old_operation(old_path);
            mount_operation new_operation(new_path);

            if (!old_operation || !new_operation)
                return -ENOENT;

            // A mount point is a filesystem boundary: a path rename cannot
            // move one and cannot replace one.  Mounts below a renamed
            // directory follow that directory instead.
            if (string_equal(old_operation.entry()->target, old_path) ||
                string_equal(new_operation.entry()->target, new_path))
                return -EBUSY;

            if (old_operation.instance()->read_only() ||
                new_operation.instance()->read_only())
                return -EROFS;

            if (old_operation.instance() != new_operation.instance())
                return -EXDEV;

            if (expected != nullptr && expected->device != 0 &&
                old_operation.instance()->device() != expected->device)
                return -EAGAIN;

            u32 nested_start = 0;

            if (descendant_of(old_path, new_path, nested_start))
                return -EINVAL;

            mount_rename_record mount_record;

            long mount_rc = 0;

            {
                core::spinlock_guard registry_guard(mount_registry_lock);

                mount_rc = rename_mount_targets_locked(old_path, new_path, &mount_record);
            }

            if (mount_rc < 0)
                return mount_rc;

            unix_rename_record record;

            long unix_rc =
                rename_unix_path(old_path, new_path, old_operation.instance(), &record);
            if (unix_rc < 0) {
                restore_mount_targets(new_path, old_path, mount_record);

                return unix_rc;
            }

            // A bound socket has no backend node; only the registry moved.
            if (unix_rc == 1)
                return 0;

            const char* old_relative = relative_path(*old_operation.entry(), old_path);
            const char* new_relative = relative_path(*new_operation.entry(), new_path);

            long renamed = 0;

            if (expected == nullptr)
                renamed =
                    old_operation.instance()->rename_sync(old_relative, new_relative);
            else
                renamed = old_operation.instance()->rename_verified_sync(
                    old_relative, new_relative, expected->inode);

            if (renamed < 0) {
                if (unix_rc == 2)
                    restore_unix_path(new_path, old_path, old_operation.instance(),
                                      record);

                restore_mount_targets(new_path, old_path, mount_record);
            }

            return renamed;
        }
    } // namespace

    namespace {
        core::task<long> rename_resolved_async(const char* old_path, const char* new_path,
                                               const node_identity* expected) {
            if (old_path == nullptr || new_path == nullptr || old_path[0] != '/' ||
                new_path[0] != '/')
                co_return -EINVAL;

            mount_operation old_operation(old_path);
            mount_operation new_operation(new_path);

            if (!old_operation || !new_operation)
                co_return -ENOENT;

            if (string_equal(old_operation.entry()->target, old_path) ||
                string_equal(new_operation.entry()->target, new_path))
                co_return -EBUSY;

            if (old_operation.instance()->read_only() ||
                new_operation.instance()->read_only())
                co_return -EROFS;

            if (old_operation.instance() != new_operation.instance())
                co_return -EXDEV;

            if (expected != nullptr && expected->device != 0 &&
                old_operation.instance()->device() != expected->device)
                co_return -EAGAIN;

            u32 nested_start = 0;

            if (descendant_of(old_path, new_path, nested_start))
                co_return -EINVAL;

            mount_rename_record mount_record;

            long mount_rc = 0;

            {
                core::spinlock_guard registry_guard(mount_registry_lock);

                mount_rc = rename_mount_targets_locked(old_path, new_path, &mount_record);
            }

            if (mount_rc < 0)
                co_return mount_rc;

            unix_rename_record record;

            long unix_rc =
                rename_unix_path(old_path, new_path, old_operation.instance(), &record);
            if (unix_rc < 0) {
                restore_mount_targets(new_path, old_path, mount_record);

                co_return unix_rc;
            }

            if (unix_rc == 1)
                co_return 0;

            const char* old_relative = relative_path(*old_operation.entry(), old_path);
            const char* new_relative = relative_path(*new_operation.entry(), new_path);

            optional<long> renamed;

            if (expected == nullptr)
                renamed =
                    co_await old_operation.instance()->rename(old_relative, new_relative);
            else
                renamed = co_await old_operation.instance()->rename_verified(
                    old_relative, new_relative, expected->inode);

            const long renamed_rc =
                renamed ? renamed.value : static_cast<long>(error_errno(renamed.error));
            if (renamed_rc < 0) {
                if (unix_rc == 2)
                    restore_unix_path(new_path, old_path, old_operation.instance(),
                                      record);

                restore_mount_targets(new_path, old_path, mount_record);
            }

            co_return renamed_rc;
        }
    } // namespace

    long rename_path_sync(const char* old_path, const char* new_path) {
        if (old_path == nullptr || new_path == nullptr || old_path[0] != '/' ||
            new_path[0] != '/')
            return -EINVAL;

        char old_resolved[path_max]{}, new_resolved[path_max]{};
        long rc = resolve_path_sync(old_path, old_resolved, sizeof old_resolved, false);
        if (rc < 0)
            return rc;

        rc = resolve_path_sync(new_path, new_resolved, sizeof new_resolved, false);
        if (rc < 0)
            return rc;

        return rename_resolved(old_resolved, new_resolved, nullptr);
    }

    long rename_path_verified_sync(const char* old_path, const char* new_path,
                                   const node_identity& expected) {
        return rename_resolved(old_path, new_path, &expected);
    }

    long link_path_sync(const char* old_path, const char* new_path, bool follow_old) {
        if (old_path == nullptr || new_path == nullptr || old_path[0] != '/' ||
            new_path[0] != '/')
            return -EINVAL;

        char old_resolved[path_max]{}, new_resolved[path_max]{};
        long rc =
            resolve_path_sync(old_path, old_resolved, sizeof old_resolved, follow_old);
        if (rc < 0)
            return rc;

        rc = resolve_path_sync(new_path, new_resolved, sizeof new_resolved, false);
        if (rc < 0)
            return rc;

        mount_operation old_operation(old_resolved);
        mount_operation new_operation(new_resolved);

        if (!old_operation || !new_operation)
            return -ENOENT;

        if (old_operation.instance()->read_only() ||
            new_operation.instance()->read_only())
            return -EROFS;

        if (old_operation.instance() != new_operation.instance())
            return -EXDEV;

        if (unix_node_type(old_resolved, old_operation.instance()) != directory_unknown)
            return -EPERM;

        if (unix_node_type(new_resolved, new_operation.instance()) != directory_unknown)
            return -EEXIST;

        return old_operation.instance()->link_sync(
            relative_path(*old_operation.entry(), old_resolved),
            relative_path(*new_operation.entry(), new_resolved));
    }

    file_type node_type_sync(const char* path) {
        if (path == nullptr || path[0] != '/')
            return directory_unknown;

        mount_operation operation(path);

        if (!operation)
            return directory_unknown;

        mount_entry* entry = operation.entry();

        // A mount point is itself a directory in the namespace.  Some
        // filesystems (notably devfs) only expose entries below their root
        // and therefore cannot describe the mount root through node_type_sync().
        if (string_equal(entry->target, path))
            return directory_dir;

        file_type unix_type = unix_node_type(path, operation.instance());
        if (unix_type != directory_unknown)
            return unix_type;

        return operation.instance()->node_type_sync(relative_path(*entry, path));
    }

    long resolve_path_sync(const char* path, char* buffer, u32 capacity,
                           bool follow_final) {
        return path_service::resolve(path, buffer, capacity, follow_final);
    }

    long resolve_path_from_sync(const char* root, const char* path, char* buffer,
                                u32 capacity, bool follow_final) {
        return path_service::resolve_from(root, path, buffer, capacity, follow_final);
    }

    core::task<long> resolve_path_from(const char* root, const char* path, char* buffer,
                                       u32 capacity, bool follow_final) {
        auto result = co_await path_service::resolve_from_async(root, path, buffer,
                                                                capacity, follow_final);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<long> resolve_path(const char* path, char* buffer, u32 capacity,
                                  bool follow_final) {
        auto result = co_await path_service::resolve_from_async("/", path, buffer,
                                                                capacity, follow_final);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<file_type> node_type(const char* path) {
        if (path == nullptr || path[0] != '/')
            co_return directory_unknown;

        mount_operation operation(path);

        if (!operation)
            co_return directory_unknown;

        mount_entry* entry = operation.entry();

        if (string_equal(entry->target, path))
            co_return directory_dir;

        const file_type unix_type = unix_node_type(path, operation.instance());
        if (unix_type != directory_unknown)
            co_return unix_type;

        auto type = co_await operation.instance()->node_type(relative_path(*entry, path));

        co_return type ? type.value : directory_unknown;
    }

    core::task<long> read_symlink(const char* path, char* buffer, u32 capacity) {
        if (path == nullptr || path[0] != '/' || buffer == nullptr || capacity == 0)
            co_return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            co_return -ENOENT;

        auto result = co_await operation.instance()->read_symlink(
            relative_path(*operation.entry(), path), buffer, capacity);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<long> node_info(const char* path, node_metadata& info) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            co_return -ENOENT;

        mount_entry* entry = operation.entry();

        if (string_equal(entry->target, path) ||
            unix_node_type(path, operation.instance()) != directory_unknown) {
            // Mount roots and unix endpoints are registry metadata: no
            // storage backend is involved, so the synchronous accessors are
            // the authoritative source.
            info.type       = node_type_sync(path);
            info.mode       = node_mode(path);
            info.inode      = node_inode(path);
            info.device     = node_device(path);
            info.nlink      = 1;
            info.uid        = node_uid(path);
            info.gid        = node_gid(path);
            info.timestamps = node_timestamps(path);

            co_return info.type == directory_unknown ? -ENOENT : 0;
        }

        auto result =
            co_await operation.instance()->node_info(relative_path(*entry, path), info);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<mm::shptr<open_file>> open_path(const char* path, u32 flags, long* error) {
        if (path == nullptr || path[0] != '/') {
            if (error != nullptr)
                *error = -EINVAL;

            co_return mm::shptr<open_file>{};
        }

        mount_operation operation(path);

        if (!operation) {
            if (error != nullptr)
                *error = -ENOENT;

            co_return mm::shptr<open_file>{};
        }

        auto result = co_await operation.instance()->open(
            relative_path(*operation.entry(), path), flags, error);

        if (!result || !result.value) {
            if (error != nullptr && !result)
                *error = static_cast<long>(error_errno(result.error));

            co_return mm::shptr<open_file>{};
        }

        auto handle = result.value;

        handle->set_path(path);
        handle->attach_mount(operation.instance());

        co_return handle;
    }

    core::task<mm::shptr<open_file>> open_creating(const char* path, u32 flags,
                                                   const creation_attributes& attributes,
                                                   long*                      error) {
        if (path == nullptr || path[0] != '/') {
            if (error != nullptr)
                *error = -EINVAL;

            co_return mm::shptr<open_file>{};
        }

        char resolved[path_max]{};

        auto resolved_result =
            co_await resolve_path(path, resolved, sizeof resolved, true);

        long rc = resolved_result ? resolved_result.value
                                  : static_cast<long>(error_errno(resolved_result.error));
        if (rc < 0) {
            if (error != nullptr)
                *error = rc;

            co_return mm::shptr<open_file>{};
        }

        node_metadata info{};

        auto info_result = co_await node_info(resolved, info);

        const long directory_error = info_result && info_result.value == 0
                                         ? directory_open_error(info.mode, flags)
                                         : 0;
        if (directory_error != 0) {
            if (error != nullptr)
                *error = directory_error;

            co_return mm::shptr<open_file>{};
        }

        mount_operation operation(resolved);

        if (!operation) {
            if (error != nullptr)
                *error = -ENOENT;

            co_return mm::shptr<open_file>{};
        }

        mm::shptr<file> unix_endpoint;

        if (lookup_unix_path(resolved, unix_endpoint) == 0) {
            auto result = open_unix_endpoint(unix_endpoint, flags);
            if (result) {
                result->set_path(resolved);
                result->attach_mount(operation.instance());
            }

            co_return result;
        }

        auto opened = co_await operation.instance()->open_creating(
            relative_path(*operation.entry(), resolved), flags, attributes, error);
        if (!opened) {
            if (error != nullptr && *error == 0)
                *error = static_cast<long>(error_errno(opened.error));

            co_return mm::shptr<open_file>{};
        }

        auto result = opened.value;
        if (result) {
            result->set_path(resolved);
            result->attach_mount(operation.instance());
        }

        co_return result;
    }

    core::task<mm::shptr<open_file>> open_verified(const char* path, u32 flags,
                                                   const node_identity& expected,
                                                   long*                error) {
        if (path == nullptr || path[0] != '/') {
            if (error != nullptr)
                *error = -EINVAL;

            co_return mm::shptr<open_file>{};
        }

        mount_operation operation(path);

        if (!operation) {
            if (error != nullptr)
                *error = -ENOENT;

            co_return mm::shptr<open_file>{};
        }

        if (expected.device != 0 && operation.instance()->device() != expected.device) {
            if (error != nullptr)
                *error = -EAGAIN;

            co_return mm::shptr<open_file>{};
        }

        mm::shptr<file> unix_endpoint;

        if (lookup_unix_path(path, unix_endpoint) == 0) {
            auto result = open_unix_endpoint(unix_endpoint, flags);
            if (result) {
                result->set_path(path);
                result->attach_mount(operation.instance());
            }
            else if (error != nullptr) {
                *error = -ENOMEM;
            }

            co_return result;
        }

        auto opened = co_await operation.instance()->open_verified(
            relative_path(*operation.entry(), path), flags, expected.inode, error);
        if (!opened) {
            if (error != nullptr && *error == 0)
                *error = static_cast<long>(error_errno(opened.error));

            co_return mm::shptr<open_file>{};
        }

        auto result = opened.value;
        if (result) {
            result->set_path(path);
            result->attach_mount(operation.instance());
        }
        else if (error != nullptr && *error == 0) {
            *error = -ENOENT;
        }

        co_return result;
    }

    core::task<mm::shptr<open_file>>
    open_creating_verified(const char* path, u32 flags, const node_identity& expected,
                           const creation_attributes& attributes, long* error) {
        if (path == nullptr || path[0] != '/') {
            if (error != nullptr)
                *error = -EINVAL;

            co_return mm::shptr<open_file>{};
        }

        mount_operation operation(path);

        if (!operation) {
            if (error != nullptr)
                *error = -ENOENT;

            co_return mm::shptr<open_file>{};
        }

        if (expected.device != 0 && operation.instance()->device() != expected.device) {
            if (error != nullptr)
                *error = -EAGAIN;

            co_return mm::shptr<open_file>{};
        }

        mm::shptr<file> unix_endpoint;

        if (lookup_unix_path(path, unix_endpoint) == 0) {
            auto result = open_unix_endpoint(unix_endpoint, flags);
            if (result) {
                result->set_path(path);
                result->attach_mount(operation.instance());
            }
            else if (error != nullptr) {
                *error = -ENOMEM;
            }

            co_return result;
        }

        auto opened = co_await operation.instance()->open_creating_verified(
            relative_path(*operation.entry(), path), flags, expected.inode, attributes,
            error);
        if (!opened) {
            if (error != nullptr && *error == 0) {
                *error = static_cast<long>(error_errno(opened.error));

                if (*error == 0)
                    *error = -EIO;
            }

            co_return mm::shptr<open_file>{};
        }

        auto result = opened.value;
        if (result) {
            result->set_path(path);
            result->attach_mount(operation.instance());
        }
        else if (error != nullptr && *error == 0) {
            *error = -EIO;
        }

        co_return result;
    }

    core::task<mm::shptr<open_file>>
    open_directory_verified(const char* path, const node_identity& expected,
                            long* error) {
        if (path == nullptr || path[0] != '/') {
            if (error != nullptr)
                *error = -EINVAL;

            co_return mm::shptr<open_file>{};
        }

        auto            type_result = co_await node_type(path);
        const file_type initial_type =
            type_result ? type_result.value : directory_unknown;

        if (initial_type != directory_dir) {
            if (error != nullptr)
                *error = initial_type == directory_unknown ? -ENOENT : -ENOTDIR;

            co_return mm::shptr<open_file>{};
        }

        mount_operation operation(path);

        if (!operation) {
            if (error != nullptr)
                *error = -ENOENT;

            co_return mm::shptr<open_file>{};
        }

        if (expected.device != 0 && operation.instance()->device() != expected.device) {
            if (error != nullptr)
                *error = -EAGAIN;

            co_return mm::shptr<open_file>{};
        }

        auto opened = co_await operation.instance()->open_verified(
            relative_path(*operation.entry(), path), ASTIA_AIO_O_DIRECTORY,
            expected.inode, error);

        // A backend may open no directory handle at all (the initrd does not
        // model directory objects).  Behind the optional that is an engaged
        // empty handle, which the synchronous form saw as a null result.
        const bool mount_opened = opened && opened.value;

        if (!mount_opened) {
            if (error != nullptr && *error != 0 && *error != -ENOENT)
                co_return mm::shptr<open_file>{};

            auto                current_result = co_await node_identity_of(path);
            const node_identity current =
                current_result ? current_result.value : node_identity{};

            if (expected.device != 0 && current.device != expected.device) {
                if (error != nullptr)
                    *error = -EAGAIN;

                co_return mm::shptr<open_file>{};
            }

            if (expected.inode != 0 && current.inode != expected.inode) {
                if (error != nullptr)
                    *error = -EAGAIN;

                co_return mm::shptr<open_file>{};
            }

            node_metadata info{};

            auto info_result = co_await node_info(path, info);

            if (!info_result || info_result.value < 0 || info.type != directory_dir) {
                if (error != nullptr)
                    *error = (!info_result || info_result.value < 0) ? -ENOENT : -ENOTDIR;

                co_return mm::shptr<open_file>{};
            }

            auto result = mm::share<open_file>(path, info.mode);

            if (!result && error != nullptr)
                *error = -ENOMEM;

            co_return result;
        }

        auto result = opened.value;
        if (result) {
            if (error != nullptr)
                *error = 0;

            result->set_path(path);
            result->attach_mount(operation.instance());
        }

        co_return result;
    }

    core::task<long> rename_path(const char* old_path, const char* new_path) {
        if (old_path == nullptr || new_path == nullptr || old_path[0] != '/' ||
            new_path[0] != '/')
            co_return -EINVAL;

        char old_resolved[path_max]{}, new_resolved[path_max]{};

        auto old_result =
            co_await resolve_path(old_path, old_resolved, sizeof old_resolved, false);

        long rc = old_result ? old_result.value
                             : static_cast<long>(error_errno(old_result.error));
        if (rc < 0)
            co_return rc;

        auto new_result =
            co_await resolve_path(new_path, new_resolved, sizeof new_resolved, false);

        rc = new_result ? new_result.value
                        : static_cast<long>(error_errno(new_result.error));
        if (rc < 0)
            co_return rc;

        auto resolved =
            co_await rename_resolved_async(old_resolved, new_resolved, nullptr);

        co_return resolved ? resolved.value
                           : static_cast<long>(error_errno(resolved.error));
    }

    core::task<long> rename_path_verified(const char* old_path, const char* new_path,
                                          const node_identity& expected) {
        if (old_path == nullptr || new_path == nullptr || old_path[0] != '/' ||
            new_path[0] != '/')
            co_return -EINVAL;

        char old_resolved[path_max]{}, new_resolved[path_max]{};

        auto old_result =
            co_await resolve_path(old_path, old_resolved, sizeof old_resolved, false);

        long rc = old_result ? old_result.value
                             : static_cast<long>(error_errno(old_result.error));
        if (rc < 0)
            co_return rc;

        auto new_result =
            co_await resolve_path(new_path, new_resolved, sizeof new_resolved, false);

        rc = new_result ? new_result.value
                        : static_cast<long>(error_errno(new_result.error));
        if (rc < 0)
            co_return rc;

        auto resolved =
            co_await rename_resolved_async(old_resolved, new_resolved, &expected);

        co_return resolved ? resolved.value
                           : static_cast<long>(error_errno(resolved.error));
    }

    core::task<long> link_path(const char* old_path, const char* new_path,
                               bool follow_old) {
        if (old_path == nullptr || new_path == nullptr || old_path[0] != '/' ||
            new_path[0] != '/')
            co_return -EINVAL;

        char old_resolved[path_max]{}, new_resolved[path_max]{};

        auto old_result = co_await resolve_path(old_path, old_resolved,
                                                sizeof old_resolved, follow_old);

        long rc = old_result ? old_result.value
                             : static_cast<long>(error_errno(old_result.error));
        if (rc < 0)
            co_return rc;

        auto new_result =
            co_await resolve_path(new_path, new_resolved, sizeof new_resolved, false);

        rc = new_result ? new_result.value
                        : static_cast<long>(error_errno(new_result.error));
        if (rc < 0)
            co_return rc;

        mount_operation old_operation(old_resolved);
        mount_operation new_operation(new_resolved);

        if (!old_operation || !new_operation)
            co_return -ENOENT;

        if (old_operation.instance()->read_only() ||
            new_operation.instance()->read_only())
            co_return -EROFS;

        if (old_operation.instance() != new_operation.instance())
            co_return -EXDEV;

        if (unix_node_type(old_resolved, old_operation.instance()) != directory_unknown)
            co_return -EPERM;

        if (unix_node_type(new_resolved, new_operation.instance()) != directory_unknown)
            co_return -EEXIST;

        auto result = co_await old_operation.instance()->link(
            relative_path(*old_operation.entry(), old_resolved),
            relative_path(*new_operation.entry(), new_resolved));

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<long> chmod_path(const char* path, file_permissions permissions) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            co_return -ENOENT;

        if (operation.instance()->read_only())
            co_return -EROFS;

        long unix_rc = unix_chmod_path(path, operation.instance(), permissions);

        if (unix_rc != -ENOENT)
            co_return unix_rc;

        auto result = co_await operation.instance()->chmod(
            relative_path(*operation.entry(), path), permissions);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<long> chmod_verified(const char* path, const node_identity& expected,
                                    file_permissions permissions) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            co_return -ENOENT;

        if (expected.device != 0 && operation.instance()->device() != expected.device)
            co_return -EAGAIN;

        if (operation.instance()->read_only())
            co_return -EROFS;

        long unix_rc = unix_chmod_path(path, operation.instance(), permissions);

        if (unix_rc != -ENOENT)
            co_return unix_rc;

        auto result = co_await operation.instance()->chmod_verified(
            relative_path(*operation.entry(), path), expected.inode, permissions);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<long> chown_path(const char* path, uid_t uid, gid_t gid,
                                bool follow_final) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        char resolved[path_max]{};

        auto resolved_result =
            co_await resolve_path(path, resolved, sizeof resolved, follow_final);

        long rc = resolved_result ? resolved_result.value
                                  : static_cast<long>(error_errno(resolved_result.error));
        if (rc < 0)
            co_return rc;

        auto                identity_result = co_await node_identity_of(resolved);
        const node_identity identity =
            identity_result ? identity_result.value : node_identity{};

        auto result = co_await chown_verified(resolved, identity, uid, gid);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<long> chown_verified(const char* path, const node_identity& expected,
                                    uid_t uid, gid_t gid) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            co_return -ENOENT;

        if (expected.device != 0 && operation.instance()->device() != expected.device)
            co_return -EAGAIN;

        if (operation.instance()->read_only())
            co_return -EROFS;

        long unix_rc = unix_chown_path(path, operation.instance(), uid, gid);

        if (unix_rc != -ENOENT)
            co_return unix_rc;

        auto result = co_await operation.instance()->chown_verified(
            relative_path(*operation.entry(), path), expected.inode, uid, gid);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<long> touch_path(const char* path, const file_timestamps& times,
                                bool follow_final) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            co_return -ENOENT;

        if (operation.instance()->read_only())
            co_return -EROFS;

        auto opened = co_await operation.instance()->open(
            relative_path(*operation.entry(), path), 0);

        mm::shptr<open_file> handle =
            opened && opened.value ? opened.value : mm::shptr<open_file>{};

        if (!handle) {
            if (!follow_final) {
                auto type_result = co_await node_type(path);

                if (type_result && type_result.value == directory_lnk)
                    co_return 0;
            }

            co_return -ENOENT;
        }

        co_return handle->parent()->touch(times);
    }

    core::task<long> read_directory(const char* path, u64 index, char* name, u32 capacity,
                                    file_type* type, u64* inode) {
        if (path == nullptr || name == nullptr || type == nullptr || capacity == 0)
            co_return -EINVAL;

        char resolved[path_max]{};

        auto resolved_result =
            co_await resolve_path(path, resolved, sizeof resolved, true);

        long rc = resolved_result ? resolved_result.value
                                  : static_cast<long>(error_errno(resolved_result.error));
        if (rc < 0)
            co_return rc;

        mount_operation operation(resolved);

        if (!operation)
            co_return -ENOENT;

        const char* relative = relative_path(*operation.entry(), resolved);

        auto first = co_await operation.instance()->read_directory(relative, index, name,
                                                                   capacity, type, inode);

        rc = first ? first.value : static_cast<long>(error_errno(first.error));

        if (rc > 0 || rc == -ENAMETOOLONG)
            co_return rc;

        if (rc < 0)
            co_return rc;

        u64 base = 0;

        while (true) {
            auto next = co_await operation.instance()->read_directory(
                relative, base, name, capacity, type, nullptr);

            rc = next ? next.value : static_cast<long>(error_errno(next.error));

            if (rc > 0) {
                ++base;
                continue;
            }

            if (rc == -ENAMETOOLONG)
                co_return rc;

            if (rc < 0)
                co_return rc;

            break;
        }

        co_return read_unix_directory(resolved, operation.instance(), index - base,
                                      astia::span<char>(name, capacity), type, inode);
    }

    core::task<long> read_directory(const mm::shptr<open_file>& directory, u64 index,
                                    char* name, u32 capacity, file_type* type,
                                    u64* inode) {
        if (!directory)
            co_return -EBADF;

        if (name == nullptr || type == nullptr || capacity == 0)
            co_return -EINVAL;

        if (!directory->mode().is_directory())
            co_return -ENOTDIR;

        mount*     owner  = directory->mount_owner();
        const auto parent = directory->parent();

        const u64 node = parent ? parent->inode() : 0;

        if (owner != nullptr && node != 0) {
            auto result = co_await owner->read_directory_node(node, index, name, capacity,
                                                              type, inode);

            co_return result ? result.value
                             : static_cast<long>(error_errno(result.error));
        }

        char path[path_max]{};

        const long path_rc = directory_path(*directory, path, sizeof path);
        if (path_rc < 0)
            co_return path_rc;

        auto result = co_await read_directory(path, index, name, capacity, type, inode);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<node_identity> node_identity_of(const char* path) {
        node_metadata info{};

        auto result = co_await node_info(path, info);

        if (!result || result.value < 0)
            co_return node_identity{};

        co_return node_identity{info.device, info.inode};
    }

    core::task<long> make_directory(const char*                path,
                                    const creation_attributes& attributes) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        char resolved[path_max]{};

        auto resolved_result =
            co_await resolve_path(path, resolved, sizeof resolved, false);

        long rc = resolved_result ? resolved_result.value
                                  : static_cast<long>(error_errno(resolved_result.error));
        if (rc < 0)
            co_return rc;

        mount_operation operation(resolved);

        if (!operation)
            co_return -ENOENT;

        if (operation.instance()->read_only())
            co_return -EROFS;

        auto result = co_await operation.instance()->mkdir(
            relative_path(*operation.entry(), resolved), attributes);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<long> make_fifo(const char* path, const creation_attributes& attributes) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        char resolved[path_max]{};

        auto resolved_result =
            co_await resolve_path(path, resolved, sizeof resolved, false);

        long rc = resolved_result ? resolved_result.value
                                  : static_cast<long>(error_errno(resolved_result.error));
        if (rc < 0)
            co_return rc;

        mount_operation operation(resolved);

        if (!operation)
            co_return -ENOENT;

        if (operation.instance()->read_only())
            co_return -EROFS;

        auto result = co_await operation.instance()->mkfifo(
            relative_path(*operation.entry(), resolved), attributes);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<long> make_symlink(const char* target, const char* path,
                                  const creation_attributes& attributes) {
        if (target == nullptr || path == nullptr || path[0] != '/')
            co_return -EINVAL;

        char resolved[path_max]{};

        auto resolved_result =
            co_await resolve_path(path, resolved, sizeof resolved, false);

        long rc = resolved_result ? resolved_result.value
                                  : static_cast<long>(error_errno(resolved_result.error));
        if (rc < 0)
            co_return rc;

        mount_operation operation(resolved);

        if (!operation)
            co_return -ENOENT;

        if (operation.instance()->read_only())
            co_return -EROFS;

        auto result = co_await operation.instance()->symlink(
            target, relative_path(*operation.entry(), resolved), attributes);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    namespace {
        core::task<long> remove_resolved_async(const char* path, bool directory,
                                               const node_identity* expected) {
            if (path == nullptr || path[0] != '/')
                co_return -EINVAL;

            char resolved[path_max]{};

            auto resolved_result =
                co_await resolve_path(path, resolved, sizeof resolved, false);

            long rc = resolved_result
                          ? resolved_result.value
                          : static_cast<long>(error_errno(resolved_result.error));
            if (rc < 0)
                co_return rc;

            mount_operation operation(resolved);

            if (!operation)
                co_return -ENOENT;

            if (operation.instance()->read_only())
                co_return -EROFS;

            if (expected != nullptr && expected->device != 0 &&
                operation.instance()->device() != expected->device)
                co_return -EAGAIN;

            long unix_rc = remove_unix_path(resolved, operation.instance(), directory);
            if (unix_rc != 0)
                co_return unix_rc > 0 ? 0 : unix_rc;

            const char* relative = relative_path(*operation.entry(), resolved);

            if (expected == nullptr) {
                auto result = co_await operation.instance()->unlink(relative, directory);

                co_return result ? result.value
                                 : static_cast<long>(error_errno(result.error));
            }

            auto result = co_await operation.instance()->unlink_verified(
                relative, directory, expected->inode);

            co_return result ? result.value
                             : static_cast<long>(error_errno(result.error));
        }
    } // namespace

    core::task<long> remove_path(const char* path, bool directory) {
        auto result = co_await remove_resolved_async(path, directory, nullptr);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    core::task<long> remove_path_verified(const char* path, bool directory,
                                          const node_identity& expected) {
        auto result = co_await remove_resolved_async(path, directory, &expected);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    long make_symlink_sync(const char* target, const char* path,
                           const creation_attributes& attributes) {
        if (target == nullptr || path == nullptr || path[0] != '/')
            return -EINVAL;

        char resolved[path_max]{};
        long rc = resolve_path_sync(path, resolved, sizeof resolved, false);
        if (rc < 0)
            return rc;

        mount_operation operation(resolved);

        if (!operation)
            return -ENOENT;

        if (operation.instance()->read_only())
            return -EROFS;

        return operation.instance()->symlink_sync(
            target, relative_path(*operation.entry(), resolved), attributes);
    }

    long read_symlink_sync(const char* path, char* buffer, u32 capacity) {
        if (path == nullptr || path[0] != '/' || buffer == nullptr || capacity == 0)
            return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            return -ENOENT;

        return operation.instance()->readlink_sync(
            relative_path(*operation.entry(), path), buffer, capacity);
    }

    file_mode node_mode(const char* path) {
        if (path == nullptr || path[0] != '/')
            return {};

        mount_operation operation(path);

        if (!operation)
            return {};

        file_mode unix_mode = unix_node_mode(path, operation.instance());

        if (unix_mode.exists())
            return unix_mode;

        mount_entry* entry = operation.entry();

        file_mode mode = operation.instance()->node_mode(relative_path(*entry, path));

        if (mode.exists())
            return mode;

        // Mirror node_type_sync(): a mount point is a directory in the namespace
        // even when the mounted filesystem cannot describe its own root.
        return string_equal(entry->target, path)
                   ? file_mode(file_type::directory, mount_point_directory_permissions)
                   : mode;
    }

    u32 node_device(const char* path) {
        if (path == nullptr || path[0] != '/')
            return 0;

        mount_operation operation(path);

        return operation ? operation.instance()->device() : 0u;
    }

    u32 node_device(const open_file& handle) {
        if (const auto* owner = handle.mount_owner())
            return owner->device();

        return node_device(handle.path());
    }

    u64 node_inode(const char* path) {
        if (path == nullptr || path[0] != '/')
            return 0;

        mount_operation operation(path);

        if (!operation)
            return 0;

        const u64 inode =
            operation.instance()->node_inode(relative_path(*operation.entry(), path));

        return inode != 0 ? inode : synthetic_inode(operation.instance()->device(), path);
    }

    u64 node_inode(const open_file& handle) {
        const u64 inode = handle.parent() ? handle.parent()->inode() : 0;

        return inode != 0 ? inode : node_inode(handle.path());
    }

    node_identity node_identity_of_sync(const char* path) {
        return {node_device(path), node_inode(path)};
    }

    bool directory_matches(const char* path, mount* owner, u64 inode) {
        if (path == nullptr || path[0] != '/' || owner == nullptr)
            return false;

        mount_operation operation(path);

        if (!operation || operation.instance() != owner)
            return false;

        return operation.instance()->node_inode(
                   relative_path(*operation.entry(), path)) == inode;
    }

    bool directory_identity(const char* path, mm::shptr<mount>& owner, u64& inode) {
        if (path == nullptr || path[0] != '/')
            return false;

        mount_operation operation(path);

        if (!operation)
            return false;

        const u64 value =
            operation.instance()->node_inode(relative_path(*operation.entry(), path));

        operation.instance()->retain_open();

        owner = mm::shptr<mount>::adopt(operation.instance(), [](void* value) {
            release_mount_reference(static_cast<mount*>(value));
        });
        inode = value;

        return true;
    }

    long directory_path(mount* owner, u64 inode, char* buffer, u32 capacity) {
        if (owner == nullptr || buffer == nullptr || capacity == 0)
            return -EINVAL;

        char relative[path_max]{};

        const long rc = owner->node_path(inode, relative, sizeof relative);
        if (rc < 0)
            return rc;

        char target[path_max]{};

        bool found = false;

        {
            core::spinlock_guard guard(mount_registry_lock);

            for (u32 i = 0; i < max_mounts; ++i) {
                if (!mounts[i].used || mounts[i].instance != owner)
                    continue;

                if (!copy_path(target, mounts[i].target))
                    continue;

                found = true;

                break;
            }
        }

        if (!found)
            return -ENOENT;

        char joined[path_max]{};
        usz  at = 0;

        if (!string_equal(target, "/")) {
            for (; target[at] != '\0' && at + 1 < sizeof joined; ++at) {
                joined[at] = target[at];
            }

            if (target[at] != '\0')
                return -ENAMETOOLONG;
        }

        if (string_equal(relative, "/")) {
            if (!string_equal(target, "/"))
                relative[0] = '\0';
        }

        for (usz i = 0; relative[i] != '\0'; ++i) {
            if (at + 1 >= sizeof joined)
                return -ENAMETOOLONG;

            joined[at++] = relative[i];
        }

        if (at == 0) {
            joined[0] = '/';
            at        = 1;
        }

        joined[at] = '\0';

        if (at + 1 > capacity)
            return -ENAMETOOLONG;

        for (usz i = 0; i <= at; ++i) {
            buffer[i] = joined[i];
        }

        return 0;
    }

    long directory_path(const open_file& directory, char* buffer, u32 capacity) {
        if (buffer == nullptr || capacity == 0)
            return -EINVAL;

        if (!directory.mode().is_directory())
            return -ENOTDIR;

        const char* saved  = directory.path();
        mount*      owner  = directory.mount_owner();
        const auto  parent = directory.parent();

        const u64 inode = parent ? parent->inode() : 0;

        if (owner != nullptr && inode != 0) {
            if (directory_matches(saved, owner, inode))
                return copy_path_bounded(buffer, saved, capacity);

            return directory_path(owner, inode, buffer, capacity);
        }

        if (saved == nullptr)
            return -EBADF;

        return copy_path_bounded(buffer, saved, capacity);
    }

    uid_t node_uid(const char* path) {
        mount_operation operation(path);

        if (!operation)
            return {};

        file_type unix_type = unix_node_type(path, operation.instance());

        return unix_type != directory_unknown
                   ? unix_node_uid(path, operation.instance())
                   : operation.instance()->node_uid(
                         relative_path(*operation.entry(), path));
    }

    gid_t node_gid(const char* path) {
        mount_operation operation(path);

        if (!operation)
            return {};

        file_type unix_type = unix_node_type(path, operation.instance());

        return unix_type != directory_unknown
                   ? unix_node_gid(path, operation.instance())
                   : operation.instance()->node_gid(
                         relative_path(*operation.entry(), path));
    }

    __attribute__((weak)) bool caller_can_access(file_mode mode, uid_t owner, gid_t group,
                                                 permission_bits want) {
        (void) owner;
        (void) group;

        return privileged_access(mode, want);
    }

    file_timestamps node_timestamps(const char* path) {
        mount_operation operation(path);

        if (!operation)
            return {};

        return operation.instance()->node_timestamps(
            relative_path(*operation.entry(), path));
    }

    long chmod_path_sync(const char* path, file_permissions permissions) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            return -ENOENT;

        if (operation.instance()->read_only())
            return -EROFS;

        long unix_rc = unix_chmod_path(path, operation.instance(), permissions);

        if (unix_rc != -ENOENT)
            return unix_rc;

        return operation.instance()->chmod_sync(relative_path(*operation.entry(), path),
                                                permissions);
    }

    long chmod_verified_sync(const char* path, const node_identity& expected,
                             file_permissions permissions) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            return -ENOENT;

        if (expected.device != 0 && operation.instance()->device() != expected.device)
            return -EAGAIN;

        if (operation.instance()->read_only())
            return -EROFS;

        long unix_rc = unix_chmod_path(path, operation.instance(), permissions);

        if (unix_rc != -ENOENT)
            return unix_rc;

        return operation.instance()->chmod_verified_sync(
            relative_path(*operation.entry(), path), expected.inode, permissions);
    }

    long chown_verified_sync(const char* path, const node_identity& expected, uid_t uid,
                             gid_t gid) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            return -ENOENT;

        if (expected.device != 0 && operation.instance()->device() != expected.device)
            return -EAGAIN;

        if (operation.instance()->read_only())
            return -EROFS;

        long unix_rc = unix_chown_path(path, operation.instance(), uid, gid);

        if (unix_rc != -ENOENT)
            return unix_rc;

        return operation.instance()->chown_verified_sync(
            relative_path(*operation.entry(), path), expected.inode, uid, gid);
    }

    long chown_path_sync(const char* path, uid_t uid, gid_t gid, bool follow_final) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        char resolved[path_max]{};
        long rc = resolve_path_sync(path, resolved, sizeof resolved, follow_final);
        if (rc < 0)
            return rc;

        return chown_verified_sync(resolved, node_identity_of_sync(resolved), uid, gid);
    }

    long touch_path_sync(const char* path, const file_timestamps& times,
                         bool follow_final) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        mount_operation operation(path);

        if (!operation)
            return -ENOENT;

        if (operation.instance()->read_only())
            return -EROFS;

        auto handle =
            operation.instance()->open_sync(relative_path(*operation.entry(), path), 0);
        if (!handle) {
            if (!follow_final && node_type_sync(path) == directory_lnk)
                return 0;

            return -ENOENT;
        }

        return handle->parent()->touch(times);
    }

    open_file::~open_file() {
        if (_parent)
            _parent->close(_flags);
    }

    namespace {
        void release_mount_reference(void* value) {
            static_cast<mount*>(value)->release_open();
        }
    } // namespace

    void open_file::attach_mount(mount* owner) {
        if (_mount.get() == owner)
            return;

        _mount = {};

        if (owner == nullptr)
            return;

        owner->retain_open();

        _mount = mm::shptr<mount>::adopt(owner, release_mount_reference);
    }

    long open_file::read(void* buf, u32 len, u64 offset) {
        if (!_parent)
            return -EBADF;

        const bool current = offset == offset_current;

        position_reservation reservation{};

        u64 actual = offset;

        if (current) {
            if (!reserve_position(len, reservation))
                return -ERANGE;

            actual = reservation.base;
        }

        io::operation operation(buf, len, actual, io::direction::input);

        io::request& request = operation.request();

        // The caller owns the position update; submit() must not resolve the
        // explicit range a second time.
        request.updates_position(false);

        if (!request.park_device()) {
            if (current)
                commit_position(reservation, 0);

            return -EAGAIN;
        }

        long result = submit(request);

        if (result == 0 && !request.complete()) {
            if (current)
                commit_position(reservation, 0);

            return -EAGAIN;
        }

        request.acknowledge();

        if (current)
            commit_position(reservation, result);

        return result;
    }

    long open_file::seek(i64 offset, i32 whence) {
        if (!_parent)
            return -EBADF;

        const file_mode mode = _parent->mode();

        if (!mode.is_regular() && !mode.is_directory())
            return -ESPIPE;

        i64 base = 0;

        switch (whence) {
        case 0:
            break;
        case 1:
            if (current_position() > static_cast<u64>(~i64{0} >> 1))
                return -EOVERFLOW;

            base = static_cast<i64>(current_position());

            break;
        case 2: {
            const long size = this->size();
            if (size < 0)
                return size;

            base = static_cast<i64>(size);

            break;
        }
        default:
            return -EINVAL;
        }

        i64 target;

        if (__builtin_add_overflow(base, offset, &target))
            return -EOVERFLOW;

        if (target < 0)
            return -EINVAL;

        set_position(static_cast<u64>(target));

        return target;
    }

    long open_file::reserve_append(u32 length, u64* offset) {
        if (!_parent || offset == nullptr)
            return -EBADF;

        auto state = position_state();
        if (!state)
            return -ENOMEM;

        core::spinlock_guard guard(state->lock);

        const long size = _parent->size();
        if (size < 0)
            return size;

        u64 base = static_cast<u64>(size);

        if (state->append_initialized && state->append_position > base)
            base = state->append_position;

        if (static_cast<u64>(length) > ~u64{0} - base)
            return -EOVERFLOW;

        const u64 end = base + static_cast<u64>(length);

        if (end > static_cast<u64>(~i64{0} >> 1))
            return -EOVERFLOW;

        state->append_position    = end;
        state->append_initialized = true;

        ++state->append_inflight;

        *offset = base;

        return 0;
    }

    void open_file::commit_append(u64 base, long written) {
        auto state = position_state();
        if (!state)
            return;

        core::spinlock_guard guard(state->lock);

        if (state->append_inflight != 0)
            --state->append_inflight;

        // Only the last outstanding reservation can still be the tail of
        // the append cursor.  Anything released earlier would overlap a
        // reservation made after it, so the cursor stays put and the next
        // reserve starts from the file size instead.
        if (state->append_inflight != 0)
            return;

        const u64 moved = written > 0 ? static_cast<u64>(written) : 0;

        state->append_position = base + moved;
    }

    long open_file::write(const void* buf, u32 len, u64 offset) {
        if (!_parent)
            return -EBADF;

        const bool current = offset == offset_current;
        const bool append =
            (_flags & static_cast<u32>(open_file_status_flags::append)) != 0;

        position_reservation reservation{};

        u64 actual = offset;

        if (append) {
            const long reserved = reserve_append(len, &actual);
            if (reserved < 0)
                return reserved;
        }
        else if (current) {
            if (!reserve_position(len, reservation))
                return -ERANGE;

            actual = reservation.base;
        }

        io::operation operation(const_cast<void*>(buf), len, actual,
                                io::direction::output);

        io::request& request = operation.request();

        // The caller owns the position update; submit() must not resolve the
        // explicit range a second time.
        request.updates_position(false);

        if (append) {
            // The reservation above is the operation's one and only; stop
            // submit() from taking a second one and leaving a hole.
            request.append_reserved(true);
            request.append_base(actual);
        }

        if (!request.park_device()) {
            if (append)
                commit_append(actual, 0);
            else if (current)
                commit_position(reservation, 0);

            return -EAGAIN;
        }

        long result = submit(request);

        if (append)
            commit_append(actual, result);

        if (result == 0 && !request.complete()) {
            if (!append && current)
                commit_position(reservation, 0);

            return -EAGAIN;
        }

        request.acknowledge();

        if (append) {
            if (result > 0)
                publish_position(actual + static_cast<u64>(result));
        }
        else if (current) {
            commit_position(reservation, result);
        }

        return result;
    }

    long open_file::submit(io::request& request) {
        if (!_parent)
            return -EBADF;

        if (!access_allows(request.direction()))
            return -EBADF;

        request.nonblock((_flags & static_cast<u32>(open_file_status_flags::nonblock)) !=
                         0);

        // Resolve the offset once, at submission, and write it back into
        // the request: every resume of a parked operation must land on the
        // same position the caller asked for, not on a moved position.
        const bool current =
            request.updates_position() && request.offset() == offset_current;
        const bool append =
            (_flags & static_cast<u32>(open_file_status_flags::append)) != 0 &&
            request.direction() == io::direction::output;
        u64 actual = request.offset();

        if (current) {
            if (append && !request.append_reserved()) {
                const u32  length = request.has_append_length() ? request.append_length()
                                                                : request.length();
                const long reserved = reserve_append(length, &actual);
                if (reserved < 0)
                    return reserved;

                request.append_base(actual);
                request.append_reserved(true);
            }
            else if (!append && !request.position_reserved()) {
                const u64 length = request.has_append_length() ? request.append_length()
                                                               : request.length();

                position_reservation reservation{};

                if (!reserve_position(length, reservation))
                    return -ERANGE;

                request.position_reserved(true);
                request.position_base(reservation.base);
                request.position_length(reservation.length);
                request.position_serial(reservation.serial);

                actual = reservation.base;
            }
        }

        request.offset(actual);

        const long result = _parent->submit(request);

        if (request.append_reserved() && request.updates_position() && result > 0)
            publish_position(actual + static_cast<u64>(result));

        if (request.position_reserved()) {
            const bool parked = result == 0 && !request.complete();

            if (!parked && (result < 0 || static_cast<u64>(result) < request.length())) {
                const u64 before = actual >= request.position_base()
                                       ? actual - request.position_base()
                                       : 0;
                const u64 moved  = before + (result > 0 ? static_cast<u64>(result) : 0);

                const position_reservation reservation{request.position_base(),
                                                       request.position_length(),
                                                       request.position_serial()};

                commit_position(reservation, static_cast<i64>(moved));
                request.position_reserved(false);
            }
        }

        return result;
    }

    u32 open_file::poll(u32 events) const {
        if (!_parent)
            return static_cast<u32>(POLLNVAL);

        auto contract = _parent->as_pollable();
        if (contract)
            return contract->poll(events, _flags);

        u32 ready = 0;

        if (_parent->as_readable())
            ready |= POLLIN;

        if (_parent->as_writable())
            ready |= POLLOUT;

        return ready & events;
    }

    long open_file::ioctl(u64 request, void* argp, usz size) {
        if (request == TIOCGNAME) {
            if (argp == nullptr || size != sizeof(struct astia_tty_name))
                return -EINVAL;

            const char* device = _parent ? _parent->device_name() : nullptr;
            const char* path   = this->path();

            if ((device == nullptr || device[0] == '\0') && path == nullptr)
                return -ENOTTY;

            auto* name = static_cast<struct astia_tty_name*>(argp);

            usz i = 0;

            if (device != nullptr && device[0] != '\0') {
                static constexpr char prefix[] = "/dev/";

                for (usz j = 0; prefix[j] != '\0'; ++j) {
                    if (i + 1 >= sizeof(name->path))
                        return -ENAMETOOLONG;

                    name->path[i++] = prefix[j];
                }

                for (usz j = 0; device[j] != '\0'; ++j) {
                    if (i + 1 >= sizeof(name->path))
                        return -ENAMETOOLONG;

                    name->path[i++] = device[j];
                }
            }
            else {
                for (; i + 1 < sizeof(name->path) && path[i] != '\0'; ++i) {
                    name->path[i] = path[i];
                }

                if (path[i] != '\0')
                    return -ENAMETOOLONG;
            }

            name->path[i] = '\0';

            return 0;
        }

        if (!_parent)
            return -EBADF;

        auto contract = _parent->as_ioctlable();
        if (!contract)
            return -ENOTTY;

        auto result = detail::await_now(contract->ioctl(request, argp, size, {}));

        return result ? static_cast<long>(result.value) : error_errno(result.error);
    }

    long open_file::acquire_controlling_terminal(i32 group) {
        if (!_parent)
            return -EBADF;

        return _parent->acquire_controlling_terminal(group);
    }

    long open_file::size() const {
        if (!_parent)
            return -EBADF;

        return _parent->size();
    }

    long open_file::truncate_sync(u64 length) {
        const long error = truncate_error();
        if (error != 0)
            return error;

        auto contract = _parent->as_truncatable();
        if (!contract)
            return -EINVAL;

        const long direct = contract->truncate_sync(length);

        if (direct != -ENOSYS)
            return direct;

        auto result = detail::await_now(contract->truncate(length, {}));

        return result ? static_cast<long>(result.value) : error_errno(result.error);
    }

    core::task<long> open_file::truncate(u64 length) {
        const long error = truncate_error();
        if (error != 0)
            co_return error;

        auto contract = _parent->as_truncatable();
        if (!contract)
            co_return -EINVAL;

        auto result = co_await contract->truncate(length, {});

        co_return result ? static_cast<long>(result.value) : error_errno(result.error);
    }

    long open_file::chmod(file_permissions permissions) {
        if (!_parent)
            return -EBADF;

        return _parent->chmod(permissions);
    }

    long open_file::sync_mapping(mm::phys_region* mapping, u64 offset, u64 length,
                                 u32 flags) {
        if (!_parent)
            return -EBADF;

        auto contract = _parent->as_mappable();
        if (!contract)
            return -ENOSYS;

        auto result =
            detail::await_now(contract->sync_mapping(mapping, offset, length, flags, {}));

        return result ? static_cast<long>(result.value) : error_errno(result.error);
    }

    mm::phys_region* open_file::mapping() const {
        if (!_parent)
            return nullptr;

        auto contract = _parent->as_mappable();

        return contract ? contract->memory_region() : nullptr;
    }

    file_mode open_file::mode() const {
        return !_parent ? _mode : _parent->mode();
    }

    file_timestamps open_file::timestamps() const {
        return !_parent ? file_timestamps{} : _parent->timestamps();
    }

    u64 open_file::mtime_sec() const {
        return !_parent ? 0 : _parent->mtime_sec();
    }

    u64 open_file::mtime_nsec() const {
        return !_parent ? 0 : _parent->mtime_nsec();
    }
} // namespace astia::fs
