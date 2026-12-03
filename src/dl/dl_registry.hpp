#pragma once

#include <astia/atomic.hpp>
#include <astia/common.hpp>

namespace astia::dl::detail {
    /// One image binding.  Rows are immutable snapshots; `handles` counts
    /// duplicate dlopen references to the same image inside one process and is
    /// the only mutable field.
    template <typename ImagePointer>
    struct binding {
        ImagePointer       img;
        u64                base = 0;
        astia::atomic<u32> handles{1};

        binding(ImagePointer image, u64 image_base, u32 handle_count = 1)
            : img(static_cast<ImagePointer&&>(image)), base(image_base),
              handles(handle_count) {}
    };

    template <typename Owner, typename Binding, u32 MaxBindings>
    struct row {
        Owner*  owner = nullptr;
        u32     count = 0;
        Binding items[MaxBindings]{};
    };

    /// What `adopt` does when the target already has a non-empty row.
    enum class adopt_policy {
        reject_occupied,
        replace_occupied,
    };

    /// Fixed row table used by the host registry tests.  The shipping DL
    /// registry is the scalable rcu::tree; this helper keeps the old row
    /// semantics covered without forcing them back into the kernel.
    template <typename Owner, typename Binding, u32 MaxRows, u32 MaxBindings>
    class row_table {
        public:
        using row_type = row<Owner, Binding, MaxBindings>;

        row_type* find(Owner* owner) {
            for (auto& value : _rows) {
                if (value.owner == owner)
                    return &value;
            }

            return nullptr;
        }

        row_type* make(Owner* owner) {
            for (auto& value : _rows) {
                if (value.owner == nullptr) {
                    value.owner = owner;

                    return &value;
                }
            }

            return nullptr;
        }

        void clear(row_type& value) {
            value.owner = nullptr;
            value.count = 0;

            for (auto& item : value.items) {
                item = {};
            }
        }

        template <typename Release>
        bool adopt(Owner* target, Owner* staging, Release release,
                   adopt_policy policy = adopt_policy::reject_occupied) {
            auto* source      = find(staging);
            auto* destination = find(target);

            if (source == nullptr || source->count == 0) {
                if (policy == adopt_policy::replace_occupied && destination != nullptr) {
                    release(*destination);
                    clear(*destination);
                }

                return true;
            }

            if (destination != nullptr) {
                if (destination->count != 0 && policy != adopt_policy::replace_occupied) {
                    release(*source);
                    clear(*source);

                    return false;
                }

                if (destination->count != 0)
                    release(*destination);

                *destination       = *source;
                destination->owner = target;

                clear(*source);

                return true;
            }

            source->owner = target;

            return true;
        }

        private:
        row_type _rows[MaxRows]{};
    };
} // namespace astia::dl::detail
