#include "tmpfs_internal.hpp"

namespace astia::fs::filesystems {
    namespace {
        /// Advance `cursor` past the next path component.  False at the end.
        /// Runs of separators are skipped, so "/a//b/" walks a then b, which
        /// is how POSIX treats them.
        bool next_component(const char*& cursor, char* out, u32 capacity) {
            if (cursor == nullptr || out == nullptr || capacity == 0)
                return false;

            while (*cursor == '/') {
                ++cursor;
            }

            if (*cursor == '\0')
                return false;

            u32 length = 0;

            while (cursor[length] != '\0' && cursor[length] != '/') {
                if (length + 1 >= capacity) {
                    out[0] = '\0';

                    return false;
                }

                out[length] = cursor[length];

                ++length;
            }

            out[length] = '\0';
            cursor += length;

            return true;
        }

        u32 name_length(const char* name) {
            u32 length = 0;

            while (name[length] != '\0') {
                ++length;
            }

            return length;
        }
    } // namespace

    tmpfs_mount::entry& tmpfs_mount::root_locked() const {
        entry& value = _root;

        if (value.name[0] == '\0') {
            value.name[0]   = '/';
            value.directory = true;
            value.mode = file_mode(file_type::directory, readonly_directory_permissions);
        }

        return value;
    }

    tmpfs_mount::entry& tmpfs_mount::node(u32 encoded) {
        return at(encoded - 1);
    }

    const tmpfs_mount::entry& tmpfs_mount::node(u32 encoded) const {
        return at(encoded - 1);
    }

    const tmpfs_mount::entry* tmpfs_mount::find_child(const entry& parent,
                                                      const char*  name) const {
        for (u32 current = parent.first_child; current != no_node;
             current     = node(current).next_sibling) {
            const entry& value = node(current);

            if (value.used && string_equal(value.name, name))
                return &value;
        }

        return nullptr;
    }

    tmpfs_mount::entry* tmpfs_mount::find_child(entry& parent, const char* name) {
        return const_cast<entry*>(
            static_cast<const tmpfs_mount*>(this)->find_child(parent, name));
    }

    const tmpfs_mount::entry* tmpfs_mount::lookup_locked(const char* path) const {
        if (path == nullptr || path[0] != '/')
            return nullptr;

        const entry* current = &root_locked();

        char component[path_max]{};

        const char* cursor = path;

        while (next_component(cursor, component, sizeof component)) {
            u32 value = 0;

            const entry* child = nullptr;

            if (!_index.empty() &&
                _index.find(current->self, component, name_length(component), value)) {
#if __STDC_HOSTED__
                fprintf(stderr, "TRACE lookup parent=%u name=%s -> %u\n", current->self,
                        component, value);
#endif
                child = &node(value);
            }
            else
                // A miss (or an index not built yet) falls back to the list
                // so a lookup never invents an ENOENT.
                child = find_child(*current, component);

            if (child == nullptr)
                return nullptr;

            current = child;
        }

        return current;
    }

    tmpfs_mount::entry* tmpfs_mount::lookup_locked(const char* path) {
        return const_cast<entry*>(
            static_cast<const tmpfs_mount*>(this)->lookup_locked(path));
    }

    tmpfs_mount::entry* tmpfs_mount::parent_of_locked(const char* path, char* name,
                                                      u32 capacity) {
        if (path == nullptr || path[0] != '/' || name == nullptr || capacity == 0)
            return nullptr;

        entry* current = &root_locked();

        char component[path_max]{};

        const char* cursor = path;

        if (!next_component(cursor, component, sizeof component))
            return nullptr;

        while (true) {
            char next[path_max]{};

            if (!next_component(cursor, next, sizeof next)) {
                u32 length = 0;

                while (component[length] != '\0' && length + 1 < capacity) {
                    name[length] = component[length];

                    ++length;
                }

                name[length] = '\0';

                return current;
            }

            entry* child = find_child(*current, component);
            if (child == nullptr)
                return nullptr;

            current = child;

            u32 length = 0;

            while (next[length] != '\0') {
                component[length] = next[length];

                ++length;
            }

            component[length] = '\0';
        }
    }

    void tmpfs_mount::attach_locked(entry& parent, entry& child) {
        child.parent       = parent.self;
        child.next_sibling = no_node;

        const bool stored =
            _index.insert(parent.self, child.name, name_length(child.name), child.self);
#if __STDC_HOSTED__
        fprintf(stderr, "TRACE attach parent=%u name=%s child=%u ok=%d\n", parent.self,
                child.name, child.self, stored ? 1 : 0);
#else
        (void) stored;
#endif

        if (parent.last_child == no_node)
            parent.first_child = child.self;
        else
            node(parent.last_child).next_sibling = child.self;

        parent.last_child = child.self;
    }

    void tmpfs_mount::detach_locked(entry& child) {
        entry& parent = child.parent == no_node ? root_locked() : node(child.parent);

        // attach_locked() keyed the child by parent.self, which is also the
        // prefix for children of the mount root (child.parent == no_node).
        const bool erased = _index.erase(parent.self, child.name, name_length(child.name));
#if __STDC_HOSTED__
        fprintf(stderr, "TRACE detach parent=%u name=%s erased=%d\n", parent.self,
                child.name, erased ? 1 : 0);
#else
        (void) erased;
#endif

        entry* previous = nullptr;

        for (u32 current = parent.first_child; current != no_node;
             current     = node(current).next_sibling) {
            entry& value = node(current);

            if (current == child.self) {
                if (previous == nullptr)
                    parent.first_child = value.next_sibling;
                else
                    previous->next_sibling = value.next_sibling;

                if (parent.last_child == child.self)
                    parent.last_child = previous == nullptr ? no_node : previous->self;

                break;
            }

            previous = &value;
        }

        child.parent       = no_node;
        child.next_sibling = no_node;
    }

    u32 tmpfs_mount::path_length_locked(const entry& value) const {
        const entry& root = root_locked();

        if (&value == &root)
            return 1;

        u32  length = 1;
        bool first  = true;

        for (const entry* current = &value; current != &root;) {
            const u32 component = name_length(current->name);

            if (!first)
                ++length;

            length += component;
            first = false;

            if (current->parent == no_node)
                break;

            current = &node(current->parent);
        }

        return length;
    }

    bool tmpfs_mount::build_path_locked(const entry& value, char* buffer,
                                        u32 capacity) const {
        if (buffer == nullptr || capacity == 0)
            return false;

        const entry& root = root_locked();

        if (&value == &root) {
            if (capacity < 2)
                return false;

            buffer[0] = '/';
            buffer[1] = '\0';

            return true;
        }

        const u32 length = path_length_locked(value);

        if (length + 1 > capacity)
            return false;

        buffer[length] = '\0';

        u32 position = length;

        for (const entry* current = &value; current != &root;) {
            const u32 component = name_length(current->name);

            position -= component;

            for (u32 index = 0; index < component; ++index) {
                buffer[position + index] = current->name[index];
            }

            position -= 1;
            buffer[position] = '/';

            if (current->parent == no_node)
                break;

            current = &node(current->parent);
        }

        return true;
    }

    tmpfs_mount::entry* tmpfs_mount::entry_for_inode_locked(u64 inode) {
        if (inode == 0)
            return nullptr;

        for (u32 i = 0; i < node_capacity(); ++i) {
            entry& value = at(i);

            if (!value.used || !value.directory || !value.target)
                continue;

            if (value.target->inode() == inode)
                return &value;
        }

        return nullptr;
    }

    bool tmpfs_mount::fits_locked(const entry& parent, const char* name) const {
        return path_length_locked(parent) + 1 + name_length(name) < path_max;
    }

    tmpfs_mount::entry* tmpfs_mount::publish_locked(entry& parent, const char* name) {
        entry* slot = allocate_entry_locked();
        if (slot == nullptr)
            return nullptr;

        u32 length = 0;

        while (name[length] != '\0' && length + 1 < path_max) {
            slot->name[length] = name[length];

            ++length;
        }

        slot->name[length] = '\0';
        slot->used         = true;

        attach_locked(parent, *slot);

        return slot;
    }
} // namespace astia::fs::filesystems
