#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/di/context.hpp>
#include <astia/fs.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/fs/socketer.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/rcu/vector.hpp>

#include "device_registry.hpp"
#include "readiness_waiter.hpp"

#include <new>

namespace astia::fs::filesystems {
    class initrd_filesystem;
    class overlay_filesystem;
    class tmpfs;
    class tmpfs_mount;
} // namespace astia::fs::filesystems

namespace astia::fs {
    struct device_registry_state {
        struct name_entry {
            bool used       = false;
            u32  slot       = ~u32{0};
            u64  generation = 0;
            char name[max_device_node_name]{};
        };

        struct node_entry {
            bool                 used       = false;
            u64                  generation = 0;
            device_node_state    state      = device_node_state::active;
            mm::shptr<file>      node{};
            file_type            type = file_type::unknown;
            file_permissions     permissions{};
            uid_t                uid          = {};
            gid_t                gid          = {};
            u32                  capabilities = 0;
            device_node_lifetime lifetime{};
            device_node_quiesce  quiesce             = nullptr;
            void*                quiesce_context     = nullptr;
            u32                  open_count          = 0;
            bool                 unregister_inflight = false;
            char                 name[max_device_node_name]{};
        };

        name_entry     names[max_device_names]{};
        node_entry     nodes[max_device_nodes]{};
        core::spinlock lock;
        u8             ready_flag = 0;
    };

    struct mount_snapshot_state {
        struct entry {
            bool used  = false;
            u32  index = 0;
            char target[path_max]{};
        };

        rcu::vector<entry> entries{};
    };

    struct readiness_state {
        readiness_waiter_registry waiters{};
        core::spinlock            lock;
    };

    struct socketer_state {
        struct slot {
            u16                 family{};
            u32                 type{};
            mm::shptr<socketer> value{};
        };

        using vector = rcu::vector<slot>;

        vector         entries{};
        core::spinlock publisher_lock;
    };

    struct fs_state {
        device_registry_state                      device_registry{};
        mount_snapshot_state                       mount_snapshot{};
        readiness_state                            readiness{};
        socketer_state                             socketer{};
        mm::shptr<filesystems::initrd_filesystem>  initrd_filesystem_instance{};
        mm::shptr<filesystems::overlay_filesystem> overlay_filesystem_instance{};
        mm::shptr<filesystems::tmpfs>              tmpfs_instance{};
        mm::shptr<filesystems::tmpfs_mount>        shared_memory{};
        core::spinlock                             instance_lock;
    };

    namespace detail {
        /// Return the context-owned filesystem state, allocating it on first
        /// use.  Lazy because the boot context exists before the heap, while
        /// filesystem init runs after the heap step.
        inline fs_state& state() {
            auto& context = di::current();

            if (auto* existing = context.get<fs_state>())
                return *existing;

            static core::spinlock init_lock;
            core::spinlock_guard  guard(init_lock);

            if (auto* existing = context.get<fs_state>())
                return *existing;

            auto value = mm::shptr<fs_state>(new fs_state());
            if (!value)
                di::fail("filesystem state allocation failed");

            context.adopt(static_cast<mm::shptr<fs_state>&&>(value));

            return *context.resolve<fs_state>();
        }

        template <typename T>
        T& lazy_instance(mm::shptr<T>& slot) {
            fs_state& state_ref = state();

            if (!slot) {
                core::spinlock_guard guard(state_ref.instance_lock);

                if (!slot) {
                    slot = mm::shptr<T>(new T());
                    if (!slot)
                        di::fail("filesystem instance allocation failed");
                }
            }

            return *slot;
        }
    } // namespace detail
} // namespace astia::fs
