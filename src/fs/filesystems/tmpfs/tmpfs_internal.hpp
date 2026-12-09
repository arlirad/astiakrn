#pragma once

#include <astia/api/errno.h>
#include <astia/strings.hpp>

#include "tmpfs.hpp"

namespace astia::fs::filesystems::tmpfs_detail {
    inline constexpr u32 oflag_write     = ASTIA_AIO_O_WRONLY;
    inline constexpr u32 oflag_rdwr      = ASTIA_AIO_O_RDWR;
    inline constexpr u32 oflag_readonly  = ASTIA_AIO_O_RDONLY;
    inline constexpr u32 oflag_access    = ASTIA_AIO_O_ACCMODE;
    inline constexpr u32 oflag_creat     = ASTIA_AIO_O_CREAT;
    inline constexpr u32 oflag_excl      = ASTIA_AIO_O_EXCL;
    inline constexpr u32 oflag_trunc     = ASTIA_AIO_O_TRUNC;
    inline constexpr u32 oflag_directory = ASTIA_AIO_O_DIRECTORY;

    inline void set_error(long* error, long value) {
        if (error != nullptr)
            *error = value;
    }

    /// Parse a tmpfs mount source.  An empty source keeps the default node
    /// budget; "nodes=<count>" requests another.  A count that overflows u32
    /// saturates: the mount then simply fails when the table cannot be
    /// allocated.  Any other source is rejected so a typo cannot silently
    /// mount with the wrong budget.
    inline bool source_capacity(const char* source, u32& capacity) {
        constexpr const char* prefix = "nodes=";

        if (source == nullptr || source[0] == '\0')
            return true;

        u32 at = 0;

        for (; prefix[at] != '\0'; ++at) {
            if (source[at] != prefix[at])
                return false;
        }

        if (source[at] == '\0')
            return false;

        u32 value = 0;

        for (; source[at] != '\0'; ++at) {
            if (source[at] < '0' || source[at] > '9')
                return false;

            const u32 digit = static_cast<u32>(source[at] - '0');

            if (value > ((~u32{0}) - digit) / 10)
                value = ~u32{0};
            else
                value = value * 10 + digit;
        }

        if (value == 0)
            return false;

        capacity = value;

        return true;
    }

    inline bool copy_path(char* dst, const char* src) {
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

    /// Copy the parent directory of `path` into `out`.
    inline bool copy_parent(char* out, const char* path) {
        if (!copy_path(out, path))
            return false;

        u32 end = 0;

        while (out[end] != '\0') {
            ++end;
        }

        while (end > 1 && out[end - 1] != '/') {
            --end;
        }

        out[end > 1 ? end - 1 : 1] = '\0';

        return true;
    }

    inline bool parent_of(const char* parent, const char* path) {
        u32 n = 0;

        while (parent[n] != '\0') {
            ++n;
        }

        if (n == 1)
            return path[0] == '/';

        for (u32 i = 0; i < n; ++i) {
            if (parent[i] != path[i])
                return false;
        }

        return path[n] == '/';
    }

    inline bool access_allowed(file_mode mode, uid_t owner, gid_t group, uid_t euid,
                               gid_t egid, permission_bits want, bool privileged) {
        if (privileged)
            return want != permission_bits::execute ||
                   mode.owner_allows(permission_bits::execute) ||
                   mode.group_allows(permission_bits::execute) ||
                   mode.other_allows(permission_bits::execute);

        if (euid == owner)
            return mode.owner_allows(want);

        if (egid == group)
            return mode.group_allows(want);

        return mode.other_allows(want);
    }
} // namespace astia::fs::filesystems::tmpfs_detail
