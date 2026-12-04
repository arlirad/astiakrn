#pragma once

#include <astia/common.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::hw {
    /// A named hardware-topology node.  Buses and devices are both nodes, so a
    /// bus can contain buses and devices, and a device can own a child bus
    /// (a PCI host bridge or a USB controller, for example).  A node has at
    /// most one parent and owns its children by shared reference.
    class node {
        public:
        static constexpr usz max_name     = 32;
        static constexpr usz max_children = 32;

        virtual ~node() {
            detach();

            // Children may outlive this node through other owners; drop the
            // back-pointer before their references are released.
            for (usz index = 0; index < _child_count; ++index) {
                if (_children[index])
                    _children[index]->_parent = nullptr;
            }
        }

        const char* name() const {
            return _name;
        }

        node* parent() const {
            return _parent;
        }

        usz child_count() const {
            return _child_count;
        }

        node* child(usz index) const {
            return index < _child_count ? _children[index].get() : nullptr;
        }

        /// Attach a shared child.  A node may only have one parent; cycles and
        /// self-parenting are rejected.  The parent holds a reference for as
        /// long as the child is attached.
        bool add_child(mm::shptr<node> child) {
            if (!child || child.get() == this || child->_parent != nullptr ||
                _child_count == max_children)
                return false;

            for (const node* cursor = this; cursor != nullptr; cursor = cursor->_parent) {
                if (cursor == child.get())
                    return false;
            }

            _children[_child_count]          = static_cast<mm::shptr<node>&&>(child);
            _children[_child_count]->_parent = this;

            ++_child_count;

            return true;
        }

        /// Attach a statically owned node without taking ownership.
        bool add_child(node& child) {
            return add_child(mm::shptr<node>::borrowed(&child));
        }

        bool remove_child(node& child) {
            for (usz index = 0; index < _child_count; ++index) {
                if (_children[index].get() != &child)
                    continue;

                _children[index]->_parent = nullptr;

                for (usz next = index; next + 1 < _child_count; ++next) {
                    _children[next] = static_cast<mm::shptr<node>&&>(_children[next + 1]);
                }

                _children[--_child_count] = {};

                return true;
            }

            return false;
        }

        void detach() {
            if (_parent != nullptr)
                _parent->remove_child(*this);
        }

        virtual bool is_bus() const {
            return false;
        }

        protected:
        explicit node(const char* name = "node") {
            set_name(name);
        }

        void set_name(const char* name) {
            usz index = 0;

            if (name != nullptr) {
                while (index + 1 < max_name && name[index] != '\0') {
                    _name[index] = name[index];

                    ++index;
                }
            }

            _name[index] = '\0';
        }

        private:
        char            _name[max_name]{};
        node*           _parent = nullptr;
        mm::shptr<node> _children[max_children]{};
        usz             _child_count = 0;
    };
} // namespace astia::hw
