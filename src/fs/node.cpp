#include "node.hpp"

#include <astia/api/errno.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/strings.hpp>

namespace astia::fs {
    namespace {
        struct vfs_node {
            vfs_node*       parent{};
            vfs_node*       first_child{};
            vfs_node*       next_sibling{};
            mount*          owner{};
            mm::shptr<file> endpoint;
            file_mode       mode{file_type::socket, file_permissions(0777)};
            uid_t           uid{};
            gid_t           gid{};
            u64             generation{};
            bool            socket{};
            char            name[path_max]{};
        };

        struct mount_root {
            mount_root* next{};
            mount*      owner{};
            vfs_node    node;
        };

        mount_root*    roots;
        core::spinlock node_lock;
        u64            next_generation = 1;

        u32 length(const char* value) {
            u32 result = 0;

            while (value[result]) {
                ++result;
            }

            return result;
        }

        bool valid_path(const char* path) {
            return path != nullptr && path[0] == '/' && length(path) < path_max;
        }

        mount_root* root_locked(mount* owner, bool create) {
            for (mount_root* root = roots; root; root = root->next) {
                if (root->owner == owner)
                    return root;
            }

            if (!create)
                return nullptr;

            auto* root = new mount_root;
            if (!root)
                return nullptr;

            root->owner        = owner;
            root->node.owner   = owner;
            root->node.name[0] = '/';
            root->node.name[1] = '\0';
            root->next         = roots;
            roots              = root;

            return root;
        }

        vfs_node* child_locked(vfs_node* parent, const char* name, u32 size) {
            for (vfs_node* child = parent->first_child; child;
                 child           = child->next_sibling) {
                if (length(child->name) == size) {
                    bool equal = true;

                    for (u32 i = 0; i < size; ++i) {
                        equal = equal && child->name[i] == name[i];
                    }

                    if (equal)
                        return child;
                }
            }

            return nullptr;
        }

        vfs_node* child_or_create_locked(vfs_node* parent, const char* name, u32 size) {
            if (auto* found = child_locked(parent, name, size))
                return found;

            auto* child = new vfs_node;
            if (!child)
                return nullptr;

            child->parent = parent;
            child->owner  = parent->owner;

            for (u32 i = 0; i < size; ++i) {
                child->name[i] = name[i];
            }

            child->name[size]   = '\0';
            child->next_sibling = parent->first_child;
            parent->first_child = child;

            return child;
        }

        vfs_node* find_locked(const char* path, mount* owner) {
            if (!valid_path(path) || !owner)
                return nullptr;

            auto* root = root_locked(owner, false);
            if (!root)
                return nullptr;

            if (string_equal(path, "/"))
                return &root->node;

            vfs_node* current = &root->node;

            u32 at = 1;

            while (path[at]) {
                const u32 begin = at;

                while (path[at] && path[at] != '/') {
                    ++at;
                }

                current = child_locked(current, path + begin, at - begin);
                if (!current)
                    return nullptr;

                if (path[at])
                    ++at;
            }

            return current;
        }

        vfs_node* find_any_locked(const char* path) {
            for (mount_root* root = roots; root; root = root->next) {
                if (auto* node = find_locked(path, root->owner))
                    return node->socket ? node : nullptr;
            }

            return nullptr;
        }

        void unlink_locked(vfs_node* node) {
            if (!node || !node->parent)
                return;

            vfs_node** link = &node->parent->first_child;

            while (*link && *link != node) {
                link = &(*link)->next_sibling;
            }

            if (*link == node)
                *link = node->next_sibling;

            node->parent       = nullptr;
            node->next_sibling = nullptr;
        }

        void prune_locked(vfs_node* node) {
            while (node && node->parent && !node->socket && !node->first_child) {
                vfs_node* parent = node->parent;

                unlink_locked(node);
                delete node;

                node = parent;
            }
        }

        bool is_descendant(vfs_node* node, vfs_node* possible_parent) {
            for (vfs_node* current = node; current; current = current->parent) {
                if (current == possible_parent)
                    return true;
            }

            return false;
        }

        bool component(const char* path, u32& at, const char*& value, u32& size) {
            while (path[at] == '/') {
                ++at;
            }

            if (!path[at])
                return false;

            const u32 begin = at;

            while (path[at] && path[at] != '/') {
                ++at;
            }

            value = path + begin;
            size  = at - begin;

            return true;
        }

        int compare_name(const char* left, const char* right) {
            u32 index = 0;

            while (left[index] && right[index]) {
                if (left[index] < right[index])
                    return -1;

                if (left[index] > right[index])
                    return 1;

                ++index;
            }

            if (!left[index] && !right[index])
                return 0;

            return left[index] ? 1 : -1;
        }

        vfs_node* next_depth_first(vfs_node* root, vfs_node* current) {
            if (current->first_child)
                return current->first_child;

            while (current != root) {
                if (current->next_sibling)
                    return current->next_sibling;

                current = current->parent;
            }

            return nullptr;
        }

        vfs_node* find_endpoint_locked(file* endpoint, u64 generation) {
            for (mount_root* root = roots; root; root = root->next) {
                for (vfs_node* node = &root->node; node;
                     node           = next_depth_first(&root->node, node)) {
                    if (node->socket && node->endpoint.get() == endpoint &&
                        (generation == 0 || node->generation == generation))
                        return node;
                }
            }

            return nullptr;
        }

        void collect_endpoints(vfs_node* node, unix_rename_record* record) {
            if (!record)
                return;

            vfs_node* root = node;

            for (vfs_node* current = node; current;
                 current           = next_depth_first(root, current)) {
                if (current->socket)
                    ++record->count;
            }
        }

        vfs_node* parent_for_final_locked(const char* path, mount* owner, bool create,
                                          const char*& name, u32& name_size) {
            auto* root = root_locked(owner, create);
            if (!root)
                return nullptr;

            vfs_node* current = &root->node;

            u32 at = 1;

            while (component(path, at, name, name_size)) {
                u32 next = at;

                while (path[next] == '/') {
                    ++next;
                }

                if (!path[next])
                    return current;

                current = create ? child_or_create_locked(current, name, name_size)
                                 : child_locked(current, name, name_size);
                if (!current)
                    return nullptr;
            }

            return nullptr;
        }

        long register_socket(const char* canonical, const mm::shptr<file>& endpoint,
                             uid_t uid, gid_t gid, u64* generation) {
            if (!valid_path(canonical) || !endpoint)
                return -EINVAL;

            mount* owner = retain_mount_for_unix_path(canonical);
            if (!owner)
                return -ENOENT;

            const char* name = nullptr;

            u32 name_size = 0;

            vfs_node* node = nullptr;

            {
                arch::interrupt_spinlock_guard guard(node_lock);
                vfs_node*                      parent =
                    parent_for_final_locked(canonical, owner, true, name, name_size);

                if (!parent || child_locked(parent, name, name_size)) {
                    guard.unlock();
                    release_mount_reference(owner);

                    return -EADDRINUSE;
                }

                node = child_or_create_locked(parent, name, name_size);
                if (!node) {
                    guard.unlock();
                    release_mount_reference(owner);

                    return -ENOMEM;
                }

                node->socket     = true;
                node->endpoint   = endpoint;
                node->owner      = owner;
                node->uid        = uid;
                node->gid        = gid;
                node->generation = next_generation++;
                if (generation)
                    *generation = node->generation;
            }

            return 0;
        }
    } // namespace

    long register_vfs_socket(const char* path, const mm::shptr<file>& endpoint, uid_t uid,
                             gid_t gid, u64* generation) {
        return register_socket(path, endpoint, uid, gid, generation);
    }

    long lookup_vfs_socket(const char* path, mm::shptr<file>& endpoint) {
        arch::interrupt_spinlock_guard guard(node_lock);
        vfs_node*                      node = find_any_locked(path);
        if (!node)
            return -ENOENT;

        endpoint = node->endpoint;

        return endpoint ? 0 : -ECONNREFUSED;
    }

    void unregister_vfs_socket(file* endpoint, u64 generation) {
        if (!endpoint)
            return;

        vfs_node* removed = nullptr;
        mount*    owner   = nullptr;

        {
            arch::interrupt_spinlock_guard guard(node_lock);

            removed = find_endpoint_locked(endpoint, generation);
            if (removed) {
                owner = removed->owner;

                vfs_node* parent = removed->parent;

                unlink_locked(removed);
                delete removed;
                prune_locked(parent);
            }
        }

        if (owner)
            release_mount_reference(owner);
    }

    file_type vfs_socket_type(const char* path, mount* owner) {
        arch::interrupt_spinlock_guard guard(node_lock);
        vfs_node*                      node = find_locked(path, owner);

        return node && node->socket ? directory_sock : directory_unknown;
    }

    file_mode vfs_socket_mode(const char* path, mount* owner) {
        arch::interrupt_spinlock_guard guard(node_lock);
        vfs_node*                      node = find_locked(path, owner);

        return node && node->socket ? node->mode : file_mode{};
    }

    uid_t vfs_socket_uid(const char* path, mount* owner) {
        arch::interrupt_spinlock_guard guard(node_lock);
        vfs_node*                      node = find_locked(path, owner);

        return node && node->socket ? node->uid : uid_t{};
    }

    gid_t vfs_socket_gid(const char* path, mount* owner) {
        arch::interrupt_spinlock_guard guard(node_lock);
        vfs_node*                      node = find_locked(path, owner);

        return node && node->socket ? node->gid : gid_t{};
    }

    long vfs_socket_chmod(const char* path, mount* owner, file_permissions permissions) {
        arch::interrupt_spinlock_guard guard(node_lock);
        vfs_node*                      node = find_locked(path, owner);

        if (!node || !node->socket)
            return -ENOENT;

        node->mode = file_mode(file_type::socket, permissions);

        return 0;
    }

    long vfs_socket_chown(const char* path, mount* owner, uid_t uid, gid_t gid) {
        arch::interrupt_spinlock_guard guard(node_lock);
        vfs_node*                      node = find_locked(path, owner);

        if (!node || !node->socket)
            return -ENOENT;

        node->uid = uid;
        node->gid = gid;

        return 0;
    }

    long vfs_remove_socket(const char* path, mount* owner, bool directory) {
        mount* released = nullptr;

        {
            arch::interrupt_spinlock_guard guard(node_lock);
            vfs_node*                      node = find_locked(path, owner);
            if (!node)
                return 0;

            if (node->socket && directory)
                return -ENOTDIR;

            if (directory && node->first_child)
                return -ENOTEMPTY;

            if (!node->socket)
                return 0;

            released = node->owner;

            vfs_node* parent = node->parent;

            unlink_locked(node);
            delete node;
            prune_locked(parent);
        }

        if (released)
            release_mount_reference(released);

        return 1;
    }

    long vfs_rename_socket(const char* old_path, const char* new_path, mount* owner,
                           unix_rename_record* record) {
        if (record) {
            record->count      = 0;
            record->moved_root = nullptr;
        }

        arch::interrupt_spinlock_guard guard(node_lock);
        vfs_node*                      source = find_locked(old_path, owner);

        if (!source || source->parent == nullptr)
            return 0;

        vfs_node* target = find_locked(new_path, owner);
        if (target == source)
            return 0;

        if (target && target->first_child)
            return source->socket ? -EISDIR : -ENOTEMPTY;

        if (target && target->socket && !source->socket)
            return -ENOTDIR;

        if (target) {
            mount*    target_owner  = target->owner;
            vfs_node* target_parent = target->parent;

            unlink_locked(target);
            delete target;
            prune_locked(target_parent);

            if (target_owner)
                release_mount_reference(target_owner);
        }

        const char* name = nullptr;

        u32 name_size = 0;

        vfs_node* parent =
            parent_for_final_locked(new_path, owner, true, name, name_size);
        if (!parent)
            return -ENOENT;

        if (is_descendant(parent, source))
            return -EINVAL;

        unlink_locked(source);

        source->parent       = parent;
        source->next_sibling = parent->first_child;
        parent->first_child  = source;

        for (u32 i = 0; i < name_size; ++i) {
            source->name[i] = name[i];
        }

        source->name[name_size] = '\0';

        if (record && !source->socket) {
            record->moved_root = source;

            collect_endpoints(source, record);
        }

        return source->socket ? 1 : 2;
    }

    void vfs_restore_socket(const char* new_prefix, const char* old_prefix, mount* owner,
                            const unix_rename_record& record) {
        (void) new_prefix;

        if (!old_prefix || !owner || !record.moved_root)
            return;

        auto*                          source = static_cast<vfs_node*>(record.moved_root);
        arch::interrupt_spinlock_guard guard(node_lock);

        if (source->owner != owner)
            return;

        const char* name = nullptr;

        u32 name_size = 0;

        vfs_node* parent =
            parent_for_final_locked(old_prefix, owner, true, name, name_size);
        if (!parent)
            return;

        unlink_locked(source);

        source->parent       = parent;
        source->next_sibling = parent->first_child;
        parent->first_child  = source;

        for (u32 i = 0; i < name_size; ++i) {
            source->name[i] = name[i];
        }

        source->name[name_size] = '\0';
    }

    long vfs_read_socket_directory(const char* directory, mount* owner, u64 index,
                                   astia::span<char> name, file_type* type, u64* inode) {
        if (!directory || !owner || !name.data() || name.empty() || !type)
            return -EINVAL;

        arch::interrupt_spinlock_guard guard(node_lock);
        vfs_node*                      parent = find_locked(directory, owner);
        if (!parent)
            return 0;

        vfs_node* selected = nullptr;

        for (vfs_node* child = parent->first_child; child; child = child->next_sibling) {
            if (!child->socket)
                continue;

            u64 ordinal = 0;

            for (vfs_node* other = parent->first_child; other;
                 other           = other->next_sibling) {
                if (other->socket && compare_name(other->name, child->name) < 0)
                    ++ordinal;
            }

            if (ordinal == index) {
                selected = child;

                break;
            }
        }

        if (!selected)
            return 0;

        const u32 size = length(selected->name);

        if (size + 1 > name.size())
            return -ENAMETOOLONG;

        for (u32 i = 0; i <= size; ++i) {
            name.data()[i] = selected->name[i];
        }

        *type = directory_sock;

        if (inode)
            *inode = 0;

        return 1;
    }
} // namespace astia::fs
