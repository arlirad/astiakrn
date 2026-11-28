#include "devfs.hpp"

#include <astia/api/errno.h>
#include <astia/mm/share.hpp>
#include <astia/strings.hpp>

#include "../../../dev/chr/tty/pty.hpp"
#include "../../../proc/proc.hpp"

namespace astia::fs::filesystems {
    namespace {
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
    }

    mm::shptr<file> devfs_mount::lookup(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        for (u32 i = 0; i < devfs_max_entries; ++i) {
            if (_entries[i].used && string_equal(_entries[i].path, path))
                return _entries[i].target;
        }

        return {};
    }

    long devfs_mount::register_file(const char* path, const mm::shptr<file>& entry) {
        core::spinlock_guard guard(_namespace_lock);

        if (!entry || path == nullptr || path[0] != '/')
            return -EINVAL;

        for (u32 i = 0; i < devfs_max_entries; ++i) {
            if (_entries[i].used && string_equal(_entries[i].path, path))
                return -EEXIST;
        }

        for (u32 i = 0; i < devfs_max_entries; ++i) {
            if (!_entries[i].used) {
                if (!copy_path(_entries[i].path, path))
                    return -ENAMETOOLONG;

                _entries[i].used   = true;
                _entries[i].target = entry;

                return 0;
            }
        }

        return -ENFILE;
    }

    long devfs_mount::unregister_file(const char* path, const mm::shptr<file>& entry) {
        core::spinlock_guard guard(_namespace_lock);

        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        for (u32 i = 0; i < devfs_max_entries; ++i) {
            if (!_entries[i].used || !string_equal(_entries[i].path, path))
                continue;

            if (entry && _entries[i].target.get() != entry.get())
                return -ENOENT;

            _entries[i].target  = {};
            _entries[i].path[0] = '\0';
            _entries[i].used    = false;

            return 0;
        }

        return -ENOENT;
    }

    mm::shptr<open_file> devfs_mount::open(const char* path, u32 flags, long* error) {
        if (string_equal(path, "/ptmx"))
            return dev::pty_open_master(flags);

        if (dev::pty_node_exists(path))
            return dev::pty_open_slave(path, flags);

        if (string_equal(path, "/tty")) {
            mm::shptr<open_file> terminal = proc::controlling_terminal();
            if (!terminal)
                return {};

            // /dev/tty is a fresh open file description over the same
            // terminal. Its access mode is the caller's, never the mode the
            // controlling terminal itself happened to be opened with.
            if (!terminal->parent())
                return {};

            return mm::share<open_file>(terminal->parent(), flags);
        }

        mm::shptr<file> target = lookup(path);
        if (target) {
            const file_mode mode  = target->mode();
            const uid_t     owner = target->uid();
            const gid_t     group = target->gid();

            const u32 access = flags & ASTIA_AIO_O_ACCMODE;

            bool allowed = true;

            if (access == ASTIA_AIO_O_RDONLY || access == ASTIA_AIO_O_RDWR)
                allowed = caller_can_access(mode, owner, group, permission_bits::read);

            if (allowed && (access == ASTIA_AIO_O_WRONLY || access == ASTIA_AIO_O_RDWR))
                allowed = caller_can_access(mode, owner, group, permission_bits::write);

            if (!allowed) {
                if (error != nullptr)
                    *error = -EACCES;

                return {};
            }

            return mm::share<open_file>(target, flags);
        }

        return {};
    }

    file_type devfs_mount::node_type(const char* path) const {
        // The node exists independently of whether the caller has a ctty;
        // only opening it requires a controlling terminal.
        if (string_equal(path, "/tty"))
            return directory_chr;

        if (dev::pty_node_is_directory(path))
            return directory_dir;

        if (dev::pty_node_exists(path) || string_equal(path, "/ptmx"))
            return directory_chr;

        mm::shptr<file> target = lookup(path);

        return target ? target->mode().type() : directory_unknown;
    }

    file_mode devfs_mount::node_mode(const char* path) const {
        if (string_equal(path, "/tty"))
            return file_mode(file_type::character, default_character_device_permissions);

        if (dev::pty_node_is_directory(path))
            return file_mode(file_type::directory, default_directory_permissions);

        if (dev::pty_node_exists(path) || string_equal(path, "/ptmx"))
            return file_mode(file_type::character, default_character_device_permissions);

        mm::shptr<file> target = lookup(path);
        if (target)
            return target->mode();

        return {};
    }

    uid_t devfs_mount::node_uid(const char* path) const {
        mm::shptr<file> target = lookup(path);

        return target ? target->uid() : uid_t{};
    }

    gid_t devfs_mount::node_gid(const char* path) const {
        mm::shptr<file> target = lookup(path);

        return target ? target->gid() : gid_t{};
    }

    fs::mount* devfs::mount(const char* source) const {
        (void) source;

        return _instance;
    }
} // namespace astia::fs::filesystems
