#pragma once

#include <astia/common.hpp>

namespace astia::core {
    /*
     * Shared handler-manifest machinery.
     *
     * A subsystem that dispatches ABI-defined operations declares a domain
     * tag and derives one handler per operation.  The framework owns only the
     * id/entry pairing, manifest validation and a small runtime table; the
     * domain owns the id and entry shapes, the validity policy and the calling
     * convention.  Syscalls, AIO opcodes and netlink message types are the
     * same idea with different domains.
     */

    /// One entry of a domain manifest: an id the domain owns and the entry
    /// point it dispatches to.
    ///
    /// A domain is a small tag type:
    ///
    ///     struct my_domain {
    ///         using id_type    = astia::u16;
    ///         using entry_type = long (*)(int);
    ///
    ///         static constexpr bool valid_id(id_type value);
    ///         static constexpr bool valid_entry(const entry_type& value);
    ///     };
    template <typename Domain>
    struct handler_descriptor {
        typename Domain::id_type    id{};
        typename Domain::entry_type entry{};
    };

    /// Validate a manifest: every id and entry is valid and no id repeats.
    ///
    /// Domains with a closed id space additionally check completeness where
    /// they consume the manifest; the duplicate and validity rules are the
    /// part every domain shares.
    template <typename Domain>
    constexpr bool valid_manifest(const handler_descriptor<Domain>* entries, usz count) {
        if (entries == nullptr && count != 0)
            return false;

        for (usz index = 0; index < count; ++index) {
            if (!Domain::valid_id(entries[index].id) ||
                !Domain::valid_entry(entries[index].entry))
                return false;

            for (usz previous = 0; previous < index; ++previous) {
                if (entries[previous].id == entries[index].id)
                    return false;
            }
        }

        return true;
    }

    /// Bounded runtime registry for one domain's handlers.
    ///
    /// Registration is rare (boot or module initialization) and the table is
    /// small, so lookup scans the used slots.  The registry stores plain
    /// values and never calls into a handler; a caller that dispatches from
    /// several contexts brings its own synchronization.
    template <typename Domain, usz Capacity>
    class handler_registry {
        public:
        using descriptor = handler_descriptor<Domain>;
        using id_type    = typename Domain::id_type;

        /// Add `value` when its id and entry are valid, the id is unused and a
        /// slot is free.
        constexpr bool install(const descriptor& value) {
            if (!Domain::valid_id(value.id) || !Domain::valid_entry(value.entry))
                return false;

            for (usz index = 0; index < Capacity; ++index) {
                if (_used[index] && _entries[index].id == value.id)
                    return false;
            }

            for (usz index = 0; index < Capacity; ++index) {
                if (_used[index])
                    continue;

                _entries[index] = value;
                _used[index]    = true;

                return true;
            }

            return false;
        }

        /// Drop the handler for `id`.  False when none was installed.
        constexpr bool uninstall(id_type id) {
            for (usz index = 0; index < Capacity; ++index) {
                if (!_used[index] || !(_entries[index].id == id))
                    continue;

                _entries[index] = {};
                _used[index]    = false;

                return true;
            }

            return false;
        }

        /// The descriptor installed for `id`, or null.
        constexpr const descriptor* find(id_type id) const {
            for (usz index = 0; index < Capacity; ++index) {
                if (_used[index] && _entries[index].id == id)
                    return &_entries[index];
            }

            return nullptr;
        }

        constexpr usz count() const {
            usz total = 0;

            for (bool used : _used) {
                if (used)
                    ++total;
            }

            return total;
        }

        private:
        descriptor _entries[Capacity]{};
        bool       _used[Capacity]{};
    };
} // namespace astia::core
