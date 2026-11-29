#pragma once

#include "ext4_disk.hpp"

namespace astia::ext4 {
    inline constexpr u32 superblock_flag_signed_hash   = 0x0001;
    inline constexpr u32 superblock_flag_unsigned_hash = 0x0002;

    /// Map the dx_root's stored hash version through the superblock's
    /// signed/unsigned hash flags, matching ext4fs_dirhash().
    u8 effective_hash_version(u8 stored_version, u32 flags);

    /// True when the effective directory hash version is one this module can
    /// reproduce byte-for-byte.
    bool directory_hash_supported(u8 version);

    /// ext4fs_dirhash() equivalent for the requested stored hash version and
    /// superblock flags.  Returns 0 when the version is unsupported.
    u32 directory_hash(const volume& v, const char* name, u32 length, u8 stored_version,
                       u32 flags);
} // namespace astia::ext4
