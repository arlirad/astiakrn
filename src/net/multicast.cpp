#include <astia/core/spinlock.hpp>
#include <astia/net/multicast.hpp>

#include "net_lock.hpp"

namespace astia::net {
    namespace {
        struct membership {
            bool     used = false;
            link_ref handle{};
            u32      group = 0;
            u32      users = 0;
        };

        /// Groups a host tracks at once; IGMP needs one slot per joined
        /// group and sockets count once through `users`.
        constexpr u32 max_memberships = 32;

        membership          table[max_memberships]{};
        core::spinlock      lock;
        multicast_change_fn change_hook = nullptr;
    } // namespace

    void set_multicast_change(multicast_change_fn fn) {
        core::spinlock_guard guard(lock);

        change_hook = fn;
    }

    bool join_multicast(link_ref handle, u32 group) {
        if (!handle)
            return false;

        multicast_change    notice{};
        multicast_change_fn hook = nullptr;

        {
            core::spinlock_guard guard(lock);

            membership* free_slot = nullptr;

            for (membership& value : table) {
                if (value.used && value.handle == handle && value.group == group) {
                    ++value.users;

                    return true;
                }

                if (!value.used && free_slot == nullptr)
                    free_slot = &value;
            }

            if (free_slot == nullptr)
                return false;

            free_slot->used   = true;
            free_slot->handle = handle;
            free_slot->group  = group;
            free_slot->users  = 1;

            notice = multicast_change{handle, group, true};
            hook   = change_hook;
        }

        // Outside the lock: the hook runs IGMP and may touch the registry.
        if (hook != nullptr)
            hook(notice);

        return true;
    }

    bool leave_multicast(link_ref handle, u32 group) {
        multicast_change    notice{};
        multicast_change_fn hook = nullptr;

        bool found = false;

        {
            core::spinlock_guard guard(lock);

            for (membership& value : table) {
                if (!value.used || value.handle != handle || value.group != group)
                    continue;

                found = true;

                if (--value.users != 0)
                    return true;

                value = {};

                notice = multicast_change{handle, group, false};
                hook   = change_hook;

                break;
            }
        }

        if (!found)
            return false;

        if (hook != nullptr)
            hook(notice);

        return true;
    }

    bool multicast_joined(link_ref handle, u32 group) {
        core::spinlock_guard guard(lock);

        for (const membership& value : table) {
            if (value.used && value.handle == handle && value.group == group)
                return true;
        }

        return false;
    }

    bool multicast_any(link_ref handle) {
        core::spinlock_guard guard(lock);

        for (const membership& value : table) {
            if (value.used && value.handle == handle)
                return true;
        }

        return false;
    }

    u32 multicast_groups(link_ref handle, u32* groups, u32 capacity) {
        core::spinlock_guard guard(lock);

        u32 count = 0;

        for (const membership& value : table) {
            if (!value.used || value.handle != handle)
                continue;

            if (count < capacity)
                groups[count] = value.group;

            ++count;
        }

        return count < capacity ? count : capacity;
    }

    void multicast_mac(u32 group, u8 out[6]) {
        out[0] = 0x01;
        out[1] = 0x00;
        out[2] = 0x5e;
        out[3] = static_cast<u8>((group >> 16) & 0x7f);
        out[4] = static_cast<u8>((group >> 8) & 0xff);
        out[5] = static_cast<u8>(group & 0xff);
    }
} // namespace astia::net
