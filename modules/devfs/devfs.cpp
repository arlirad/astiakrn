#include "devfs.hpp"

#include <astia/api/errno.h>
#include <astia/dev/pty.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/fs/namespace.hpp>
#include <astia/log.hpp>
#include <astia/mm/share.hpp>
#include <astia/proc/terminal.hpp>
#include <astia/strings.hpp>

#ifndef ASTIA_DEVFS_HOST_TEST
#include <astia/core/task.hpp>
#include <astia/error.hpp>
#include <astia/module.hpp>

#include <new>
#endif

namespace {
    using devfs_logs = astia::log::context<"devfs">;
} // namespace

namespace astia::fs::filesystems {
    namespace {
        /// Device registrations report a generation-tagged inode so a caller
        /// can capture the node it inspected and require the open to bind that
        /// same registration.  The tag bit keeps the value clear of the VFS
        /// synthetic inode, which sets the top bit.
        constexpr u64 device_inode_tag       = u64{1} << 62;
        constexpr u64 device_inode_slot_bits = 8;
        constexpr u64 device_inode_slot_mask = (u64{1} << device_inode_slot_bits) - 1;
        constexpr u64 device_inode_generation_mask = (u64{1} << 54) - 1;

        const char* node_name(const char* path) {
            if (path == nullptr)
                return nullptr;

            return path[0] == '/' ? path + 1 : path;
        }

        u64 device_inode(const device_node_handle& handle) {
            return device_inode_tag |
                   ((handle.generation & device_inode_generation_mask)
                    << device_inode_slot_bits) |
                   (static_cast<u64>(handle.slot) & device_inode_slot_mask);
        }

        bool decode_device_inode(u64 inode, device_node_handle& handle) {
            if ((inode & device_inode_tag) == 0)
                return false;

            const u32 slot = static_cast<u32>(inode & device_inode_slot_mask);
            const u64 generation =
                (inode >> device_inode_slot_bits) & device_inode_generation_mask;

            if (slot >= max_device_nodes || generation == 0)
                return false;

            handle = {slot, generation};

            return true;
        }

        long copy_directory_entry(const char* text, file_type entry_type, u64 entry_inode,
                                  char* name, u32 capacity, file_type* type, u64* inode) {
            u32 length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            if (length + 1 > capacity)
                return -ENAMETOOLONG;

            for (u32 i = 0; i <= length; ++i) {
                name[i] = text[i];
            }

            *type = entry_type;

            if (inode != nullptr)
                *inode = entry_inode;

            return 1;
        }

        bool reserved_name(const char* name) {
            return string_equal(name, "tty") || string_equal(name, "ptmx") ||
                   string_equal(name, "pts");
        }

        bool has_slash(const char* name) {
            for (const char* cursor = name; *cursor != '\0'; ++cursor) {
                if (*cursor == '/')
                    return true;
            }

            return false;
        }

        /// Return the single-component child name when `canonical` is a
        /// direct entry below the registered directory `dir`.
        const char* direct_child_name(const char* canonical, const char* dir) {
            if (canonical == nullptr || dir == nullptr)
                return nullptr;

            const char* name   = canonical;
            const char* cursor = dir;

            while (*cursor != '\0') {
                if (*name != *cursor)
                    return nullptr;

                ++name;
                ++cursor;
            }

            if (*name != '/')
                return nullptr;

            ++name;

            if (*name == '\0')
                return nullptr;

            for (const char* probe = name; *probe != '\0'; ++probe) {
                if (*probe == '/')
                    return nullptr;
            }

            return name;
        }

        bool access_allowed(const device_node_info& info, u32 flags) {
            const file_mode mode = file_mode(info.type, info.permissions);

            const u32 access = flags & ASTIA_AIO_O_ACCMODE;

            bool allowed = true;

            if (access == ASTIA_AIO_O_RDONLY || access == ASTIA_AIO_O_RDWR)
                allowed = fs::caller_can_access(mode, info.uid, info.gid,
                                                permission_bits::read);

            if (allowed && (access == ASTIA_AIO_O_WRONLY || access == ASTIA_AIO_O_RDWR))
                allowed = fs::caller_can_access(mode, info.uid, info.gid,
                                                permission_bits::write);

            return allowed;
        }
    } // namespace

    mm::shptr<open_file> devfs_mount::open_sync(const char* path, u32 flags,
                                                long* error) {
        return open_node(path, flags, 0, false, error);
    }

    mm::shptr<open_file> devfs_mount::open_verified_sync(const char* path, u32 flags,
                                                         u64 inode, long* error) {
        return open_node(path, flags, inode, true, error);
    }

    mm::shptr<open_file> devfs_mount::open_node(const char* path, u32 flags, u64 inode,
                                                bool verified, long* error) {
        const char* name = node_name(path);
        if (name == nullptr) {
            if (error != nullptr)
                *error = -EINVAL;

            return {};
        }

        if (string_equal(name, "ptmx"))
            return dev::pty_open_master(flags);

        if (dev::pty_node_is_directory(name))
            return {};

        if (dev::pty_node_exists(name))
            return dev::pty_open_slave(name, flags);

        if (string_equal(name, "tty")) {
            mm::shptr<open_file> terminal = proc::controlling_terminal();

            if (!terminal || !terminal->parent())
                return {};

            // /dev/tty is a fresh open file description over the same
            // terminal. Its access mode is the caller's, never the mode the
            // controlling terminal itself happened to be opened with.
            return mm::share<open_file>(terminal->parent(), flags);
        }

        mm::shptr<file>              target;
        mm::shptr<device_node_lease> lease;
        device_node_info             info{};

        long rc = 0;

        if (verified && inode != 0) {
            device_node_handle expected{};

            if (!decode_device_inode(inode, expected)) {
                device_node_info current{};

                if (fs::lookup_device_node(name, current) == 0) {
                    if (error != nullptr)
                        *error = -EAGAIN;

                    return {};
                }

                if (error != nullptr)
                    *error = -ENOENT;

                return {};
            }

            rc = fs::open_device_node_verified(name, expected, target, lease, &info);
        }
        else {
            rc = fs::open_device_node(name, target, lease, &info);
        }

        if (rc < 0) {
            if (error != nullptr)
                *error = rc;

            return {};
        }

        // The permission decision uses the metadata returned with the bound
        // node, not a second lookup, so a re-registration between the check
        // and the open cannot authorize a different object.
        if (!access_allowed(info, flags)) {
            if (error != nullptr)
                *error = -EACCES;

            return {};
        }

        if (mm::shptr<file> instance = target->open_instance(flags))
            target = static_cast<mm::shptr<file>&&>(instance);

        auto result = mm::share<open_file>(target, flags);
        if (!result) {
            if (error != nullptr)
                *error = -ENOMEM;

            return {};
        }

        result->attach_node_lease(static_cast<mm::shptr<device_node_lease>&&>(lease));

        return result;
    }

    long devfs_mount::read_directory_sync(const char* path, u64 index, char* name,
                                          u32 capacity, file_type* type, u64* inode) {
        if (name == nullptr || type == nullptr || capacity == 0)
            return -EINVAL;

        const char* dir = node_name(path);
        if (dir == nullptr)
            return -EINVAL;

        if (dir[0] == '\0') {
            if (index == 0)
                return copy_directory_entry("tty", directory_chr, 0, name, capacity, type,
                                            inode);

            if (index == 1)
                return copy_directory_entry("ptmx", directory_chr, 0, name, capacity,
                                            type, inode);

            if (index == 2)
                return copy_directory_entry("pts", directory_dir, 0, name, capacity, type,
                                            inode);

            u64 ordinal        = 0;
            u64 registry_index = 0;

            while (true) {
                device_node_info info{};

                const long rc = fs::enumerate_device_nodes(registry_index++, info);
                if (rc <= 0)
                    return rc;

                if (reserved_name(info.name) || has_slash(info.name))
                    continue;

                if (ordinal++ != index - 3)
                    continue;

                return copy_directory_entry(info.name, info.type,
                                            device_inode(info.handle), name, capacity,
                                            type, inode);
            }
        }

        if (string_equal(dir, "pts")) {
            for (u64 ordinal = 0;; ++ordinal) {
                char child[16]{};

                if (!dev::pty_node_at(ordinal, child, sizeof child))
                    return 0;

                if (ordinal != index)
                    continue;

                return copy_directory_entry(child, directory_chr, 0, name, capacity, type,
                                            inode);
            }
        }

        device_node_info directory{};

        if (fs::lookup_device_node(dir, directory) < 0 ||
            directory.type != file_type::directory)
            return -ENOTDIR;

        u64 ordinal        = 0;
        u64 registry_index = 0;

        while (true) {
            device_node_info info{};

            const long rc = fs::enumerate_device_nodes(registry_index++, info);
            if (rc <= 0)
                return rc;

            const char* child = direct_child_name(info.name, dir);
            if (child == nullptr)
                continue;

            if (ordinal++ != index)
                continue;

            return copy_directory_entry(child, info.type, device_inode(info.handle), name,
                                        capacity, type, inode);
        }
    }

    file_type devfs_mount::node_type_sync(const char* path) const {
        const char* name = node_name(path);
        if (name == nullptr)
            return directory_unknown;

        if (string_equal(name, "tty"))
            return directory_chr;

        if (dev::pty_node_is_directory(name))
            return directory_dir;

        if (dev::pty_node_exists(name) || string_equal(name, "ptmx"))
            return directory_chr;

        device_node_info info{};

        if (fs::lookup_device_node(name, info) < 0)
            return directory_unknown;

        return info.type;
    }

    file_mode devfs_mount::node_mode(const char* path) const {
        const char* name = node_name(path);
        if (name == nullptr)
            return {};

        if (string_equal(name, "tty"))
            return file_mode(file_type::character, default_character_device_permissions);

        if (dev::pty_node_is_directory(name))
            return file_mode(file_type::directory, default_directory_permissions);

        if (dev::pty_node_exists(name) || string_equal(name, "ptmx"))
            return file_mode(file_type::character, default_character_device_permissions);

        device_node_info info{};

        if (fs::lookup_device_node(name, info) < 0)
            return {};

        return file_mode(info.type, info.permissions);
    }

    namespace {
        /// The file behind a /dev name.  Pty nodes are served from the tty
        /// objects; everything else comes from the core device registry.
        long node_file(const char* path, mm::shptr<file>& target) {
            const char* name = node_name(path);
            if (name == nullptr)
                return -EINVAL;

            if (dev::pty_node_exists(name)) {
                mm::shptr<open_file> opened = dev::pty_open_slave(name, ASTIA_AIO_O_RDWR);

                if (!opened || !opened->parent())
                    return -ENODEV;

                target = opened->parent();

                return 0;
            }

            mm::shptr<device_node_lease> lease;

            return fs::open_device_node(name, target, lease);
        }
    } // namespace

    long devfs_mount::chmod_verified_sync(const char* path, u64 inode,
                                          file_permissions permissions) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        if (inode != 0) {
            const u64 current = node_inode(path);

            if (current != 0 && current != inode)
                return -EAGAIN;
        }

        mm::shptr<file> target;

        const long rc = node_file(path, target);
        if (rc < 0)
            return rc;

        return target ? target->chmod(permissions) : -ENODEV;
    }

    long devfs_mount::chmod_sync(const char* path, file_permissions permissions) {
        return chmod_verified_sync(path, 0, permissions);
    }

    long devfs_mount::chown_verified_sync(const char* path, u64 inode, uid_t uid,
                                          gid_t gid) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        if (inode != 0) {
            const u64 current = node_inode(path);

            if (current != 0 && current != inode)
                return -EAGAIN;
        }

        mm::shptr<file> target;

        const long rc = node_file(path, target);
        if (rc < 0)
            return rc;

        return target ? target->chown(uid, gid) : -ENODEV;
    }

    long devfs_mount::chown_sync(const char* path, uid_t uid, gid_t gid) {
        return chown_verified_sync(path, 0, uid, gid);
    }

    u64 devfs_mount::node_inode(const char* path) const {
        const char* name = node_name(path);
        if (name == nullptr)
            return 0;

        if (string_equal(name, "tty") || dev::pty_node_is_directory(name) ||
            dev::pty_node_exists(name) || string_equal(name, "ptmx"))
            return 0;

        device_node_info info{};

        if (fs::lookup_device_node(name, info) < 0)
            return 0;

        return device_inode(info.handle);
    }

    uid_t devfs_mount::node_uid(const char* path) const {
        device_node_info info{};

        return fs::lookup_device_node(node_name(path), info) == 0 ? info.uid : uid_t{};
    }

    gid_t devfs_mount::node_gid(const char* path) const {
        device_node_info info{};

        return fs::lookup_device_node(node_name(path), info) == 0 ? info.gid : gid_t{};
    }

    fs::mount* devfs::mount(const char* source) const {
        (void) source;

        return _instance;
    }
} // namespace astia::fs::filesystems

#ifndef ASTIA_DEVFS_HOST_TEST
namespace {
    // The kernel does not run .init_array, so namespace-scope objects with
    // virtual functions would keep null vtables when devfs is linked in.
    // Function-local statics are initialized inline on first use instead.
    astia::fs::filesystems::devfs& devfs_type_instance() {
        static astia::fs::filesystems::devfs value;

        return value;
    }

    astia::fs::filesystems::devfs_mount& devfs_mount_instance() {
        static astia::fs::filesystems::devfs_mount value;

        return value;
    }
} // namespace

/// Mount /dev without the module loader.  Ports that link devfs into the
/// kernel (big-endian 64-bit targets have no ELF64 module loader yet) call
/// this from their init step; the module path below uses the same sequence.
bool astia_devfs_builtin_mount() {
    devfs_type_instance().attach(&devfs_mount_instance());

    if (astia::fs::register_type(&devfs_type_instance()) < 0) {
        devfs_logs::error("register_type failed");

        return false;
    }

    const long mount_rc = astia::fs::mount_type("devfs", "/dev");
    if (mount_rc < 0) {
        devfs_logs::error("mount_type /dev rc=%ld", mount_rc);

        return false;
    }

    if (astia::fs::activate_device_namespace() < 0) {
        devfs_logs::error("activate_device_namespace failed");

        return false;
    }

    devfs_logs::info("mounted /dev");

    return true;
}

astia::core::task<void> module_main() {
    co_return astia_devfs_builtin_mount() ? astia::error_t::enone : astia::error_t::eio;
}
#endif
