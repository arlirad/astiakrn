#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/fs/types.hpp>
#include <astia/sysvars.hpp>

#include "../proc/proc.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::sys::syscalls {
    struct sysctl
        : sys::syscall_handler<sysctl, sys::syscall_id::sysctl, sys::syscall_mode::sync> {
        static i64 invoke(user_ptr<char> path, user_ptr<u8> value, user_ptr<u64> length,
                          u32 flags) {
            auto* owner = proc::current_process();
            if (owner == nullptr)
                return -ESRCH;

            constexpr u32 read_flag  = SYSCTL_READ;
            constexpr u32 write_flag = SYSCTL_WRITE;

            if ((flags & ~(read_flag | write_flag)) != 0 ||
                ((flags & read_flag) != 0) == ((flags & write_flag) != 0))
                return -EINVAL;

            char path_copy[sysvars::path_capacity]{};

            if (!copy_in_string(span<char>(path_copy, sizeof path_copy), path))
                return -EFAULT;

            const auto entry = sysvars::find(path_copy);
            if (!entry)
                return -ENOENT;

            const auto length_validated = length.validate();
            if (!length_validated)
                return -EFAULT;

            u64 requested = 0;

            if (!copy_in(&requested, length_validated.value.bytes()))
                return -EFAULT;

            const bool reading = (flags & read_flag) != 0;

            const fs::file_mode permissions(fs::file_type::regular,
                                            fs::file_permissions(entry.value.mode));

            if (!owner->can_access(
                    permissions, uid_t{entry.value.uid}, gid_t{entry.value.gid},
                    reading ? fs::permission_bits::read : fs::permission_bits::write))
                return -EACCES;

            if (reading) {
                // Stage in kernel memory: a string copy may not run while the
                // user buffer is touched, and the user pages may fault.
                char staging[sysvars::string_capacity_max]{};
                u32  needed = 0;

                if (entry.value.type == sysvars::kind::string) {
                    usz written = 0;

                    if (!sysvars::load_string(
                            entry.value, span<char>(staging, sizeof staging), written))
                        return -EINVAL;

                    needed = static_cast<u32>(written + 1);
                }
                else {
                    u64 scalar = 0;

                    if (!sysvars::load(entry.value, scalar))
                        return -EINVAL;

                    // Stage the value in its native representation: the ABI
                    // hands userspace a plain u32/u64/bool, so a big-endian
                    // port must not see little-endian bytes.
                    switch (entry.value.type) {
                    case sysvars::kind::u32: {
                        const u32 narrowed = static_cast<u32>(scalar);

                        __builtin_memcpy(staging, &narrowed, sizeof narrowed);

                        needed = sizeof narrowed;

                        break;
                    }
                    case sysvars::kind::u64:
                        __builtin_memcpy(staging, &scalar, sizeof scalar);

                        needed = sizeof scalar;

                        break;
                    case sysvars::kind::boolean: {
                        const bool flag = scalar != 0;

                        __builtin_memcpy(staging, &flag, sizeof flag);

                        needed = sizeof flag;

                        break;
                    }
                    case sysvars::kind::string:
                        return -EINVAL;
                    }
                }

                if (requested < needed) {
                    const u64 required = needed;

                    if (!copy_out(length_validated.value.bytes(), &required))
                        return -EFAULT;

                    return -ENOSPC;
                }

                const auto destination = value.validate(needed);

                if (!destination || !copy_out(destination.value.bytes(needed), staging))
                    return -EFAULT;

                const u64 done = needed;

                if (!copy_out(length_validated.value.bytes(), &done))
                    return -EFAULT;

                return 0;
            }

            if (requested == 0 || requested > sysvars::string_capacity_max)
                return -EINVAL;

            if (entry.value.type == sysvars::kind::string) {
                if (requested + 1 > sysvars::string_capacity_max)
                    return -ENOSPC;
            }
            else if (requested != sysvars::value_size(entry.value)) {
                return -EINVAL;
            }

            const auto source = value.validate(static_cast<usz>(requested));
            if (!source)
                return -EFAULT;

            char staging[sysvars::string_capacity_max]{};

            if (!copy_in(staging, source.value.bytes(static_cast<usz>(requested))))
                return -EFAULT;

            if (entry.value.type == sysvars::kind::string) {
                const span<const char> text(staging, static_cast<usz>(requested));

                if (!sysvars::store_string(entry.value, text))
                    return -EINVAL;

                return 0;
            }

            u64 scalar = 0;

            switch (entry.value.type) {
            case sysvars::kind::u32: {
                u32 narrowed = 0;

                __builtin_memcpy(&narrowed, staging, sizeof narrowed);

                scalar = narrowed;

                break;
            }
            case sysvars::kind::u64:
                __builtin_memcpy(&scalar, staging, sizeof scalar);
                break;
            case sysvars::kind::boolean:
                scalar = static_cast<u8>(staging[0]) != 0 ? 1 : 0;
                break;
            case sysvars::kind::string:
                return -EINVAL;
            }

            if (!sysvars::store(entry.value, scalar))
                return -EINVAL;

            return 0;
        }
    };
} // namespace astia::sys::syscalls
