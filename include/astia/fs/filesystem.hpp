#pragma once

#include <astia/core/task.hpp>
#include <astia/fs/mount.hpp>

namespace astia::fs {
    inline constexpr u32 invalid_filesystem_slot = ~u32{0};

    struct filesystem_registration {
        u32 slot       = invalid_filesystem_slot;
        u32 generation = 0;

        constexpr bool valid() const {
            return slot != invalid_filesystem_slot && generation != 0;
        }
    };

    /// A registered filesystem type is a factory for mount instances.
    /// Type objects are module-owned and static; mount() returns the
    /// mounted instance, not a second filesystem type.
    class filesystem {
        public:
        virtual const char*       name() const                    = 0;
        virtual astia::fs::mount* mount(const char* source) const = 0;

        /// Coroutine factory used by the runtime mount path.  The default
        /// keeps memory-backed types on their synchronous factory; a storage
        /// backend overrides it and awaits its superblock read.
        virtual core::task<astia::fs::mount*> mount_async(const char* source) const;

        virtual bool owns_mount() const {
            return false;
        }

        virtual void destroy_mount(astia::fs::mount*) const {}
    };

    long register_type(const filesystem* type);
    long register_type(const filesystem* type, filesystem_registration& registration);
    long unregister_type(filesystem_registration& registration);
    long unregister_type(const filesystem* type);
    long mount_type(const char* type, const char* target, const char* source = nullptr);
    core::task<long> mount_type_async(const char* type, const char* target,
                                      const char* source = nullptr);
    /// Remove a non-root mount after all handles and child mounts are gone.
    long unmount_type(const char* target);

    /// Make `new_root` (an existing mount point) the filesystem root.  Every
    /// mount that currently sits on the old root moves below `put_old`, which
    /// must be a directory below `new_root`; mounts already inside the new
    /// root are rebased onto it.  The caller owns the root and its cwd.
    long pivot_root_type(const char* new_root, const char* put_old);
} // namespace astia::fs
