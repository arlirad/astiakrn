#include "device_registry.hpp"

#include <astia/api/errno.h>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/mm/share.hpp>
#include <astia/strings.hpp>

#include "state.hpp"

namespace astia::fs {
    namespace {
        using name_entry = device_registry_state::name_entry;
        using node_entry = device_registry_state::node_entry;
        using node_table = node_entry[max_device_nodes];

        device_registry_state& registry_service() {
            return detail::state().device_registry;
        }

        node_table& device_nodes() {
            return registry_service().nodes;
        }

        u32 length_of(const char* value) {
            u32 length = 0;

            while (value != nullptr && value[length] != '\0') {
                ++length;
            }

            return length;
        }

        bool canonical_name(const char* value) {
            if (value == nullptr || value[0] == '\0' || value[0] == '/')
                return false;

            const u32 length = length_of(value);

            if (length >= max_device_node_name || value[length - 1] == '/')
                return false;

            u32 start = 0;

            for (u32 i = 0; i <= length; ++i) {
                if (value[i] != '/' && value[i] != '\0')
                    continue;

                const u32 component = i - start;
                if (component == 0)
                    return false;

                if ((component == 1 && value[start] == '.') ||
                    (component == 2 && value[start] == '.' && value[start + 1] == '.'))
                    return false;

                start = i + 1;
            }

            return true;
        }

        bool copy_name(char* destination, const char* source) {
            if (destination == nullptr || source == nullptr)
                return false;

            u32 i = 0;

            for (; source[i] != '\0' && i + 1 < max_device_node_name; ++i) {
                destination[i] = source[i];
            }

            if (source[i] != '\0')
                return false;

            destination[i] = '\0';

            return true;
        }

        u32 derive_capabilities(file& node) {
            u32 capabilities = 0;

            if (node.as_readable())
                capabilities |= static_cast<u32>(device_node_capability::readable);

            if (node.as_writable())
                capabilities |= static_cast<u32>(device_node_capability::writable);

            if (node.as_pollable())
                capabilities |= static_cast<u32>(device_node_capability::pollable);

            if (node.as_ioctlable())
                capabilities |= static_cast<u32>(device_node_capability::ioctlable);

            if (node.as_mappable())
                capabilities |= static_cast<u32>(device_node_capability::mappable);

            if (node.as_truncatable())
                capabilities |= static_cast<u32>(device_node_capability::truncatable);

            if (node.as_syncable())
                capabilities |= static_cast<u32>(device_node_capability::syncable);

            return capabilities;
        }

        bool supported_type(file_type type) {
            return type == file_type::character || type == file_type::block ||
                   type == file_type::fifo || type == file_type::socket ||
                   type == file_type::directory;
        }

        node_entry* find_node_locked(u32 slot, u64 generation) {
            if (slot >= max_device_nodes)
                return nullptr;

            node_entry& entry = device_nodes()[slot];

            if (!entry.used || entry.generation != generation)
                return nullptr;

            return &entry;
        }

        u32 find_name_locked(const char* value) {
            for (u32 i = 0; i < max_device_names; ++i) {
                if (registry_service().names[i].used &&
                    string_equal(registry_service().names[i].name, value))
                    return i;
            }

            return max_device_names;
        }

        void clear_node_locked(node_entry& entry) {
            entry.node                = {};
            entry.used                = false;
            entry.state               = device_node_state::active;
            entry.type                = file_type::unknown;
            entry.permissions         = {};
            entry.uid                 = {};
            entry.gid                 = {};
            entry.capabilities        = 0;
            entry.lifetime            = {};
            entry.quiesce             = nullptr;
            entry.quiesce_context     = nullptr;
            entry.open_count          = 0;
            entry.unregister_inflight = false;
            entry.name[0]             = '\0';
        }

        void fill_info_locked(node_entry& entry, u32 slot, u64 generation,
                              device_node_info& info) {
            info              = {};
            info.handle       = {slot, generation};
            info.type         = entry.type;
            info.permissions  = entry.permissions;
            info.uid          = entry.uid;
            info.gid          = entry.gid;
            info.capabilities = entry.capabilities;
            info.state        = entry.state;
            info.open_count   = entry.open_count;

            copy_name(info.name, entry.name);
        }

        long open_resolved_device_node(const char*                   canonical,
                                       const device_node_handle*     expected,
                                       mm::shptr<file>&              node,
                                       mm::shptr<device_node_lease>& lease,
                                       device_node_info*             info) {
            node  = {};
            lease = {};

            if (info != nullptr)
                *info = {};

            if (!canonical_name(canonical))
                return -EINVAL;

            if (!device_namespace_ready())
                return -ENODEV;

            u32 slot       = ~u32{0};
            u64 generation = 0;

            {
                core::spinlock_guard guard(registry_service().lock);

                const u32 index = find_name_locked(canonical);

                if (index == max_device_names)
                    return -ENOENT;

                slot       = registry_service().names[index].slot;
                generation = registry_service().names[index].generation;

                if (expected != nullptr &&
                    !(device_node_handle{slot, generation} == *expected))
                    return -EAGAIN;

                node_entry* entry = find_node_locked(slot, generation);
                if (entry == nullptr)
                    return -ENOENT;

                if (entry->state != device_node_state::active)
                    return -EBUSY;

                if (entry->type == file_type::directory)
                    return -EISDIR;

                node = entry->node;

                ++entry->open_count;

                if (info != nullptr)
                    fill_info_locked(*entry, slot, generation, *info);
            }

            lease = mm::share<device_node_lease>(slot, generation);
            if (!lease) {
                device_node_lifetime lifetime{};
                mm::shptr<file>      released;

                {
                    core::spinlock_guard guard(registry_service().lock);

                    node_entry* entry = find_node_locked(slot, generation);

                    if (entry != nullptr) {
                        if (entry->open_count != 0)
                            --entry->open_count;

                        if (entry->state == device_node_state::retired &&
                            entry->open_count == 0) {
                            lifetime = entry->lifetime;

                            clear_node_locked(*entry);
                        }
                    }

                    released = static_cast<mm::shptr<file>&&>(node);
                }

                released = {};

                if (lifetime.release != nullptr)
                    lifetime.release(lifetime.context);

                if (info != nullptr)
                    *info = {};

                return -ENOMEM;
            }

            return 0;
        }
    } // namespace

    device_node_lease::device_node_lease(u32 slot, u64 generation)
        : slot_(slot), generation_(generation) {}

    device_node_lease::~device_node_lease() {
        device_node_lifetime lifetime{};

        {
            core::spinlock_guard guard(registry_service().lock);

            if (slot_ >= max_device_nodes)
                return;

            node_entry& entry = device_nodes()[slot_];

            if (!entry.used || entry.generation != generation_)
                return;

            if (entry.open_count != 0)
                --entry.open_count;

            if (entry.state == device_node_state::retired && entry.open_count == 0) {
                lifetime = entry.lifetime;

                clear_node_locked(entry);
            }
        }

        if (lifetime.release != nullptr)
            lifetime.release(lifetime.context);
    }

    long register_device_node(const device_node_descriptor& descriptor,
                              device_node_handle&           handle) {
        handle = {};

        if (descriptor.version != device_node_descriptor_version)
            return -EINVAL;

        if (!canonical_name(descriptor.name))
            return -EINVAL;

        if (!supported_type(descriptor.type))
            return -EINVAL;

        if (descriptor.type == file_type::directory) {
            if (descriptor.node)
                return -EINVAL;
        }
        else if (!descriptor.node) {
            return -EINVAL;
        }

        if ((descriptor.lifetime.retain == nullptr) !=
            (descriptor.lifetime.release == nullptr))
            return -EINVAL;

        if (descriptor.aliases.size() > max_device_aliases)
            return -EINVAL;

        const char* requested[1 + max_device_aliases]{};

        u32 requested_count = 1;

        requested[0] = descriptor.name;

        for (usz i = 0; i < descriptor.aliases.size(); ++i) {
            const char* alias = descriptor.aliases[i];

            if (!canonical_name(alias))
                return -EINVAL;

            for (u32 j = 0; j < requested_count; ++j) {
                if (string_equal(requested[j], alias))
                    return -EINVAL;
            }

            requested[requested_count++] = alias;
        }

        const u32 derived = descriptor.node ? derive_capabilities(*descriptor.node) : 0;

        if (descriptor.capabilities != 0 && (descriptor.capabilities & ~derived) != 0)
            return -EINVAL;

        if (descriptor.lifetime.retain != nullptr)
            descriptor.lifetime.retain(descriptor.lifetime.context);

        long result = -ENFILE;

        {
            core::spinlock_guard guard(registry_service().lock);

            u32 free_node = max_device_nodes;

            for (u32 i = 0; i < max_device_nodes; ++i) {
                if (!device_nodes()[i].used) {
                    free_node = i;

                    break;
                }
            }

            if (free_node != max_device_nodes) {
                u32 free_names = 0;

                for (u32 i = 0; i < max_device_names; ++i) {
                    if (!registry_service().names[i].used)
                        ++free_names;
                }

                if (free_names < requested_count) {
                    result = -ENOSPC;
                }
                else {
                    bool collision = false;

                    for (u32 i = 0; i < requested_count && !collision; ++i) {
                        if (find_name_locked(requested[i]) != max_device_names)
                            collision = true;
                    }

                    if (collision) {
                        result = -EEXIST;
                    }
                    else {
                        node_entry& entry = device_nodes()[free_node];

                        entry.used = true;
                        entry.generation =
                            entry.generation + 1 == 0 ? 1 : entry.generation + 1;
                        entry.state           = device_node_state::active;
                        entry.node            = descriptor.node;
                        entry.type            = descriptor.type;
                        entry.permissions     = descriptor.permissions;
                        entry.uid             = descriptor.uid;
                        entry.gid             = descriptor.gid;
                        entry.capabilities    = descriptor.capabilities != 0
                                                    ? descriptor.capabilities
                                                    : derived;
                        entry.lifetime        = descriptor.lifetime;
                        entry.quiesce         = descriptor.quiesce;
                        entry.quiesce_context = descriptor.quiesce_context;
                        entry.open_count      = 0;

                        copy_name(entry.name, descriptor.name);

                        for (u32 i = 0; i < requested_count; ++i) {
                            for (u32 slot = 0; slot < max_device_names; ++slot) {
                                if (registry_service().names[slot].used)
                                    continue;

                                registry_service().names[slot].used = true;
                                registry_service().names[slot].slot = free_node;
                                registry_service().names[slot].generation =
                                    entry.generation;

                                copy_name(registry_service().names[slot].name,
                                          requested[i]);

                                break;
                            }
                        }

                        handle = {free_node, entry.generation};
                        result = 0;
                    }
                }
            }
        }

        if (result != 0 && descriptor.lifetime.release != nullptr)
            descriptor.lifetime.release(descriptor.lifetime.context);

        return result;
    }

    long unregister_device_node(device_node_handle handle) {
        if (!handle.valid())
            return -EINVAL;

        device_node_quiesce quiesce         = nullptr;
        void*               quiesce_context = nullptr;

        u64 generation = 0;

        {
            core::spinlock_guard guard(registry_service().lock);

            node_entry* entry = find_node_locked(handle.slot, handle.generation);

            if (entry == nullptr || entry->state == device_node_state::retired)
                return -ENOENT;

            // Only one task may drive quiesce/removal.  A concurrent caller
            // gets deterministic retry semantics instead of invoking the
            // producer callback twice or racing the lifetime release.
            if (entry->unregister_inflight)
                return -EBUSY;

            entry->state               = device_node_state::stopping;
            entry->unregister_inflight = true;
            quiesce                    = entry->quiesce;
            quiesce_context            = entry->quiesce_context;
            generation                 = entry->generation;
        }

        if (quiesce != nullptr) {
            const long result = quiesce(quiesce_context, generation);
            if (result < 0) {
                core::spinlock_guard guard(registry_service().lock);

                node_entry* entry = find_node_locked(handle.slot, handle.generation);

                if (entry != nullptr && entry->unregister_inflight)
                    entry->unregister_inflight = false;

                return result;
            }
        }

        mm::shptr<file>      released;
        device_node_lifetime lifetime{};

        {
            core::spinlock_guard guard(registry_service().lock);

            node_entry* entry = find_node_locked(handle.slot, handle.generation);

            if (entry == nullptr)
                return -ENOENT;

            for (u32 i = 0; i < max_device_names; ++i) {
                if (registry_service().names[i].used &&
                    registry_service().names[i].slot == handle.slot &&
                    registry_service().names[i].generation == handle.generation) {
                    registry_service().names[i].used       = false;
                    registry_service().names[i].slot       = ~u32{0};
                    registry_service().names[i].generation = 0;
                    registry_service().names[i].name[0]    = '\0';
                }
            }

            entry->unregister_inflight = false;
            entry->quiesce             = nullptr;
            entry->quiesce_context     = nullptr;
            entry->state               = device_node_state::retired;
            entry->name[0]             = '\0';

            released = static_cast<mm::shptr<file>&&>(entry->node);

            if (entry->open_count == 0) {
                lifetime = entry->lifetime;

                clear_node_locked(*entry);
            }
        }

        // Drop the registry's file reference before releasing the producer
        // lifetime token.  If opens still hold the file, the lease keeps the
        // token pinned until the final lease is destroyed.
        released = {};

        if (lifetime.release != nullptr)
            lifetime.release(lifetime.context);

        return 0;
    }

    long lookup_device_node(const char* canonical, device_node_info& info) {
        info = {};

        if (!canonical_name(canonical))
            return -EINVAL;

        if (!device_namespace_ready())
            return -ENODEV;

        core::spinlock_guard guard(registry_service().lock);

        const u32 index = find_name_locked(canonical);

        if (index == max_device_names)
            return -ENOENT;

        node_entry* entry = find_node_locked(registry_service().names[index].slot,
                                             registry_service().names[index].generation);
        if (entry == nullptr)
            return -ENOENT;

        if (entry->state != device_node_state::active)
            return -EBUSY;

        fill_info_locked(*entry, registry_service().names[index].slot,
                         registry_service().names[index].generation, info);

        return 0;
    }

    long enumerate_device_nodes(u64 index, device_node_info& info) {
        info = {};

        if (!device_namespace_ready())
            return -ENODEV;

        core::spinlock_guard guard(registry_service().lock);

        u64 ordinal = 0;

        for (u32 i = 0; i < max_device_names; ++i) {
            if (!registry_service().names[i].used)
                continue;

            node_entry* entry = find_node_locked(registry_service().names[i].slot,
                                                 registry_service().names[i].generation);

            if (entry == nullptr || entry->state != device_node_state::active)
                continue;

            if (ordinal++ != index)
                continue;

            fill_info_locked(*entry, registry_service().names[i].slot,
                             registry_service().names[i].generation, info);

            // fill_info_locked() records the canonical node name; an alias
            // has to be listed under the name the caller can open.
            if (!copy_name(info.name, registry_service().names[i].name))
                return -EINVAL;

            return 1;
        }

        return 0;
    }

    long open_device_node(const char* canonical, mm::shptr<file>& node,
                          mm::shptr<device_node_lease>& lease, device_node_info* info) {
        return open_resolved_device_node(canonical, nullptr, node, lease, info);
    }

    long open_device_node_verified(const char* canonical, device_node_handle expected,
                                   mm::shptr<file>&              node,
                                   mm::shptr<device_node_lease>& lease,
                                   device_node_info*             info) {
        return open_resolved_device_node(canonical, &expected, node, lease, info);
    }

    bool device_namespace_ready() {
        return astia::atomic_ref<u8>(registry_service().ready_flag)
                   .load(astia::memory_order::acquire) != 0;
    }

    long activate_device_namespace() {
        core::spinlock_guard guard(registry_service().lock);

        if (registry_service().ready_flag != 0)
            return -EEXIST;

        astia::atomic_ref<u8>(registry_service().ready_flag)
            .store(u8{1}, astia::memory_order::release);

        return 0;
    }

    void reset_device_registry() {
        device_node_lifetime lifetimes[max_device_nodes]{};

        {
            mm::shptr<file> released[max_device_nodes];

            {
                core::spinlock_guard guard(registry_service().lock);

                for (u32 i = 0; i < max_device_nodes; ++i) {
                    if (!device_nodes()[i].used)
                        continue;

                    released[i]  = static_cast<mm::shptr<file>&&>(device_nodes()[i].node);
                    lifetimes[i] = device_nodes()[i].lifetime;

                    // Keep the generation monotonic so a handle from before a
                    // reset can never alias the slot's next occupant.
                    clear_node_locked(device_nodes()[i]);
                }

                for (u32 i = 0; i < max_device_names; ++i) {
                    registry_service().names[i] = name_entry{};
                }

                astia::atomic_ref<u8>(registry_service().ready_flag)
                    .store(u8{0}, astia::memory_order::release);
            }
        }

        for (u32 i = 0; i < max_device_nodes; ++i) {
            if (lifetimes[i].release != nullptr)
                lifetimes[i].release(lifetimes[i].context);
        }
    }
} // namespace astia::fs
