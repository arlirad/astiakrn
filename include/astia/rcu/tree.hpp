#pragma once

#include <astia/arch/cpu.hpp>
#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/optional.hpp>
#include <astia/span.hpp>

#include <type_traits>

#include <new>

namespace astia::rcu {
    /// One published tree record.  `Key` is an unsigned integer; the value is
    /// copied into the snapshot so callers own their own reference.
    template <typename Key, typename T>
    struct tree_entry {
        Key key{};
        u32 generation = 0;
        T   value{};
    };

    /// Key types accepted by the tree: a trivially copyable value that fits in
    /// a u32 and can be converted to it.  This covers plain integers, enums,
    /// and the kernel's domain_id wrappers such as pid_t.
    template <typename Key>
    concept tree_key = sizeof(Key) <= sizeof(u64) && std::is_trivially_copyable_v<Key> &&
                       (std::is_integral_v<Key> || std::is_enum_v<Key> ||
                        requires(Key key) { raw_id(key); } ||
                        requires(Key key) { static_cast<u64>(key); });

    /// Persistent crit-bit (Patricia) tree with lock-free readers.
    ///
    /// Writers never mutate published nodes.  An update clones only the path
    /// from the root to the changed leaf, retains the shared subtrees, and
    /// publishes the new root.  Nodes are reference counted, so an old version
    /// lives exactly as long as a reader still holds its root.  There is no
    /// retired list, no grace period, and no RCU domain.
    ///
    /// A reader pins the root in a tiny versioned window: it publishes itself
    /// in one of two parity counters, revalidates the version, retains the
    /// root, and leaves the window.  Traversal then runs on that retained
    /// snapshot.  A writer publishes, advances the version, waits for readers
    /// in the old parity to leave the pin window, and drops the old root.  A
    /// reader that already retained the old root keeps it alive through the
    /// refcount even though the registry no longer references it.
    template <typename Key, typename T>
    class tree {
        static_assert(tree_key<Key>, "tree keys must be 64-bit-like values");

        struct node {
            astia::atomic<u32> refs{0};
            bool               leaf     = false;
            u32                bit      = 0;
            node*              child[2] = {nullptr, nullptr};
            Key                key{};
            u32                generation = 0;
            T                  value{};
        };

        class read_guard {
            public:
            explicit read_guard(const tree& owner) : _root(owner.pin_root()) {}

            ~read_guard() {
                release_node(_root);
            }

            read_guard(const read_guard&)            = delete;
            read_guard& operator=(const read_guard&) = delete;

            node* root() const {
                return _root;
            }

            private:
            node* _root = nullptr;
        };

        public:
        tree() = default;

        ~tree() {
            clear();
        }

        tree(const tree&)            = delete;
        tree& operator=(const tree&) = delete;

        /// Publish a new key.  Fails only for a duplicate key or allocation
        /// failure; there is no fixed slot count.
        bool insert(Key key, u32 generation, const T& value) {
            core::spinlock_guard guard(_writer);

            return insert_locked(key, generation, value);
        }

        /// Like insert(), but runs `predicate` under the writer lock before
        /// publishing.  Registration uses this to keep the per-uid process
        /// count and the insertion atomic without a second registry lock.
        template <typename Predicate>
        bool insert_if(Key key, u32 generation, const T& value, Predicate predicate) {
            core::spinlock_guard guard(_writer);

            if (!predicate())
                return false;

            return insert_locked(key, generation, value);
        }

        /// Insert a new key or replace the value of an existing one.
        bool insert_or_assign(Key key, u32 generation, const T& value) {
            core::spinlock_guard guard(_writer);

            return assign_locked(key, generation, value);
        }

        /// Unlink a key and copy its value into `removed`.  Readers that still
        /// hold the previous root keep their own immutable version of the tree.
        bool remove(Key key, T& removed) {
            core::spinlock_guard guard(_writer);

            const u64 wanted = key_bits(key);

            node* root = _root.load(memory_order::relaxed);
            if (root == nullptr)
                return false;

            node* path[64]{};

            u32 sides[64]{};

            u32 depth = 0;

            node* current = root;

            while (current != nullptr && !current->leaf) {
                if (depth >= 64)
                    return false;

                path[depth]  = current;
                sides[depth] = (wanted >> current->bit) & 1u;
                current      = current->child[sides[depth]];

                ++depth;
            }

            if (current == nullptr || key_bits(current->key) != wanted)
                return false;

            T candidate = current->value;

            if (depth == 0) {
                publish(nullptr);
                (void) _size.fetch_sub(1, memory_order::relaxed);

                removed = static_cast<T&&>(candidate);

                return true;
            }

            node* parent = path[depth - 1];

            const u32 parent_side = sides[depth - 1];

            node* sibling = parent->child[1u - parent_side];

            retain_node(sibling);

            node* new_root = sibling;

            for (u32 i = depth - 1; i != 0; --i) {
                node* old = path[i - 1];

                const u32 old_side = sides[i - 1];

                node* clone = allocate_node();
                if (clone == nullptr) {
                    release_node(new_root);

                    return false;
                }

                clone->bit                  = old->bit;
                clone->child[old_side]      = new_root;
                clone->child[1u - old_side] = old->child[1u - old_side];

                retain_node(old->child[1u - old_side]);

                new_root = clone;
            }

            publish(new_root);
            (void) _size.fetch_sub(1, memory_order::relaxed);

            removed = static_cast<T&&>(candidate);

            return true;
        }

        /// Retain a value for the caller.  The walk is lock-free; the returned
        /// copy owns its own reference for whatever `T` is.
        optional<T> retain(Key key) const {
            const u64 wanted = key_bits(key);

            read_guard guard(*this);

            node* found = find_leaf(guard.root(), wanted);

            if (found == nullptr || key_bits(found->key) != wanted)
                return {};

            return optional<T>(found->value);
        }

        bool contains(Key key) const {
            const u64 wanted = key_bits(key);

            read_guard guard(*this);

            node* found = find_leaf(guard.root(), wanted);

            return found != nullptr && key_bits(found->key) == wanted;
        }

        u32 size() const {
            return _size.load(memory_order::acquire);
        }

        /// In-order walk; for a crit-bit trie that is ascending key order.
        /// The callback must not mutate the tree.
        template <typename F>
        void for_each(F&& callback) const {
            read_guard guard(*this);

            visit(guard.root(), callback);
        }

        /// Copy up to `out.size()` entries whose key is at least `cursor`.
        /// Start with `cursor == 0` and advance it to the last returned key
        /// plus one for the next page.
        u32 snapshot(u64 cursor, span<tree_entry<Key, T>> out) const {
            if (out.empty())
                return 0;

            u32 count = 0;

            read_guard guard(*this);

            auto collect = [&](Key key, u32 generation, const T& value) {
                if (static_cast<usz>(count) >= out.size() ||
                    static_cast<u64>(key_bits(key)) < cursor)
                    return;

                out[count].key        = key;
                out[count].generation = generation;
                out[count].value      = value;

                ++count;
            };

            visit(guard.root(), collect);

            return count;
        }

        /// Publish an empty root.  A reader that already retained the old root
        /// keeps its immutable snapshot alive until it releases it.
        void clear() {
            core::spinlock_guard guard(_writer);

            publish(nullptr);

            (void) _size.exchange(0, memory_order::relaxed);
        }

        private:
        bool assign_locked(Key key, u32 generation, const T& value) {
            const u64 wanted = key_bits(key);

            node* root = _root.load(memory_order::relaxed);
            if (root == nullptr)
                return insert_locked(key, generation, value);

            node* path[64]{};

            u32 sides[64]{};
            u32 depth = 0;

            node* current = root;

            while (current != nullptr && !current->leaf) {
                if (depth >= 64)
                    return false;

                path[depth]  = current;
                sides[depth] = (wanted >> current->bit) & 1u;
                current      = current->child[sides[depth]];

                ++depth;
            }

            if (current == nullptr)
                return false;

            if (key_bits(current->key) != wanted)
                return insert_locked(key, generation, value);

            node* leaf = make_leaf(key, generation, value);
            if (leaf == nullptr)
                return false;

            node* new_root = leaf;

            for (u32 i = depth; i != 0; --i) {
                node* old = path[i - 1];

                const u32 old_side = sides[i - 1];

                node* clone = allocate_node();
                if (clone == nullptr) {
                    release_node(new_root);

                    return false;
                }

                clone->bit                  = old->bit;
                clone->child[old_side]      = new_root;
                clone->child[1u - old_side] = old->child[1u - old_side];

                retain_node(old->child[1u - old_side]);

                new_root = clone;
            }

            publish(new_root);

            return true;
        }

        bool insert_locked(Key key, u32 generation, const T& value) {
            const u64 wanted = key_bits(key);

            node* root = _root.load(memory_order::relaxed);
            if (root == nullptr) {
                node* leaf = make_leaf(key, generation, value);
                if (leaf == nullptr)
                    return false;

                publish(leaf);
                (void) _size.fetch_add(1, memory_order::relaxed);

                return true;
            }

            node* path[64]{};

            u32 sides[64]{};
            u32 depth = 0;

            node* current = root;

            while (current != nullptr && !current->leaf) {
                if (depth >= 64)
                    return false;

                path[depth]  = current;
                sides[depth] = (wanted >> current->bit) & 1u;
                current      = current->child[sides[depth]];

                ++depth;
            }

            if (current == nullptr || key_bits(current->key) == wanted)
                return false;

            const u32 new_bit = highest_bit(wanted ^ key_bits(current->key));

            u32 level = 0;

            while (level < depth && path[level]->bit > new_bit) {
                ++level;
            }

            node* subtree = level == 0 ? root : path[level - 1]->child[sides[level - 1]];

            node* leaf = make_leaf(key, generation, value);
            if (leaf == nullptr)
                return false;

            node* branch = allocate_node();
            if (branch == nullptr) {
                release_node(leaf);

                return false;
            }

            const u32 side = (wanted >> new_bit) & 1u;

            branch->bit              = new_bit;
            branch->child[side]      = leaf;
            branch->child[1u - side] = subtree;

            retain_node(subtree);

            node* new_root = branch;

            for (u32 i = level; i != 0; --i) {
                node* old = path[i - 1];

                const u32 old_side = sides[i - 1];

                node* clone = allocate_node();
                if (clone == nullptr) {
                    release_node(new_root);

                    return false;
                }

                clone->bit                  = old->bit;
                clone->child[old_side]      = new_root;
                clone->child[1u - old_side] = old->child[1u - old_side];

                retain_node(old->child[1u - old_side]);

                new_root = clone;
            }

            publish(new_root);
            (void) _size.fetch_add(1, memory_order::relaxed);

            return true;
        }

        static u64 key_bits(Key key) {
            if constexpr (requires { raw_id(key); })
                return raw_id(key);
            else
                return static_cast<u64>(key);
        }

        static u32 highest_bit(u64 value) {
            return 63u - static_cast<u32>(__builtin_clzll(value));
        }

        static node* allocate_node() {
            auto* result = new (std::nothrow) node;
            if (result != nullptr)
                result->refs.store(1, memory_order::relaxed);

            return result;
        }

        static void retain_node(node* value) {
            if (value != nullptr)
                (void) value->refs.fetch_add(1, memory_order::relaxed);
        }

        static void release_node(node* value) {
            if (value == nullptr)
                return;

            if (value->refs.fetch_sub(1, memory_order::acq_rel) != 1)
                return;

            if (!value->leaf) {
                release_node(value->child[0]);
                release_node(value->child[1]);
            }

            delete value;
        }

        static node* make_leaf(Key key, u32 generation, const T& value) {
            node* result = allocate_node();
            if (result == nullptr)
                return nullptr;

            result->leaf       = true;
            result->key        = key;
            result->generation = generation;
            result->value      = value;

            return result;
        }

        static node* find_leaf(node* root, u64 wanted) {
            node* current = root;

            while (current != nullptr && !current->leaf) {
                current = current->child[(wanted >> current->bit) & 1u];
            }

            return current;
        }

        template <typename F>
        static void visit(node* current, F& callback) {
            if (current == nullptr)
                return;

            if (current->leaf) {
                callback(current->key, current->generation, current->value);

                return;
            }

            visit(current->child[0], callback);
            visit(current->child[1], callback);
        }

        /// Pin the current root: choose the version's parity, announce the
        /// pin, revalidate the version, and retain the root before leaving the
        /// window.  The validation makes a reader that raced with a publish
        /// restart instead of traversing a version it never counted in.
        ///
        /// The pin, the revalidation and the writer's drain below are
        /// seq_cst: the reader may load the root just before a writer
        /// publishes, and the writer may check the pin counter just before
        /// the reader announces.  On a weakly ordered CPU the reader's
        /// revalidation could then still read the old version and retain a
        /// root the writer has already freed.  With seq_cst that store-buffer
        /// interleaving is forbidden: either the writer observes the pin and
        /// waits, or the reader observes the incremented version and
        /// restarts.
        node* pin_root() const {
            while (true) {
                const usz version = _version.load(memory_order::acquire);

                node* root = _root.load(memory_order::acquire);

                const u32 parity = static_cast<u32>(version & 1u);

                // The pin window must not be preempted: a thread stopped
                // between fetch_add and fetch_sub keeps the old parity
                // pinned, and the next writer spins forever in publish().
                // Masking interrupts keeps the pin duration bounded even
                // when this is called from a preemptible syscall path.

                arch::interrupt_guard gate;

                (void) _pins[parity].fetch_add(1, memory_order::seq_cst);

                if (_version.load(memory_order::seq_cst) == version) {
                    retain_node(root);
                    (void) _pins[parity].fetch_sub(1, memory_order::release);

                    return root;
                }

                (void) _pins[parity].fetch_sub(1, memory_order::release);
                gate.unlock();

                arch::cpu::relax();
            }
        }

        /// Publish a new root and release the registry's reference to the old
        /// one once no reader is still inside the old version's pin window.
        void publish(node* next) {
            const usz version = _version.load(memory_order::relaxed);

            node* old = _root.load(memory_order::relaxed);

            _root.store(next, memory_order::release);
            (void) _version.fetch_add(1, memory_order::seq_cst);

            const u32 parity = static_cast<u32>(version & 1u);

            while (_pins[parity].load(memory_order::seq_cst) != 0) {
                arch::cpu::relax();
            }

            release_node(old);
        }

        mutable astia::atomic<u32> _pins[2]{};
        astia::atomic<usz>         _version{0};
        astia::atomic<node*>       _root{nullptr};
        astia::atomic<u32>         _size{0};
        core::spinlock             _writer;
    };
} // namespace astia::rcu
