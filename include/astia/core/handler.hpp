#pragma once

#include <astia/common.hpp>

namespace astia::core {
    /*
     * Shared handler-manifest machinery.
     *
     * A subsystem that dispatches ABI-defined operations declares a domain
     * tag and derives one handler per operation.  The framework owns only the
     * id/entry pairing, manifest validation, a small runtime table and the
     * ownership bookkeeping; the domain owns the id and entry shapes, the
     * validity policy and the calling convention.  Syscalls, AIO opcodes and
     * netlink message types are the same idea with different domains.
     */

    /// Identity of whatever owns a registered handler.  Zero is the kernel
    /// and its built-in handlers; module loaders pass a token that keeps a
    /// module's registrations distinguishable until it unloads.
    using owner_id = u64;

    inline constexpr owner_id kernel_owner = 0;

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

    /// A domain's runtime interface to the shared registry.  Domains register
    /// one of these at init; the registry then installs and drops handlers
    /// without knowing any domain's descriptor type.
    struct handler_domain {
        using install_fn         = bool (*)(const void* descriptor, owner_id owner);
        using count_owner_fn     = usz (*)(owner_id owner);
        using uninstall_owner_fn = void (*)(owner_id owner);

        u32                tag             = 0;
        const char*        name            = nullptr;
        install_fn         install         = nullptr;
        count_owner_fn     count_owner     = nullptr;
        uninstall_owner_fn uninstall_owner = nullptr;
    };

    inline constexpr usz handler_domain_capacity = 8;

    namespace detail {
        inline handler_domain* handler_domains[handler_domain_capacity]{};

        inline handler_domain* find_handler_domain(u32 tag) {
            for (handler_domain* domain : handler_domains) {
                if (domain != nullptr && domain->tag == tag)
                    return domain;
            }

            return nullptr;
        }
    } // namespace detail

    /// Register one domain.  False when the tag is zero or taken, a callback
    /// is missing, or the table is full.  Registration happens at init.
    inline bool register_handler_domain(handler_domain& value) {
        if (value.tag == 0 || value.name == nullptr || value.install == nullptr ||
            value.count_owner == nullptr || value.uninstall_owner == nullptr)
            return false;

        if (detail::find_handler_domain(value.tag) != nullptr)
            return false;

        for (handler_domain*& entry : detail::handler_domains) {
            if (entry != nullptr)
                continue;

            entry = &value;

            return true;
        }

        return false;
    }

    /// Drop a domain registration.
    inline void unregister_handler_domain(handler_domain& value) {
        for (handler_domain*& entry : detail::handler_domains) {
            if (entry == &value)
                entry = nullptr;
        }
    }

    /// Install one domain descriptor under `owner`.
    inline bool install_handler(u32 tag, const void* descriptor, owner_id owner) {
        handler_domain* domain = detail::find_handler_domain(tag);

        return domain != nullptr && descriptor != nullptr &&
               domain->install(descriptor, owner);
    }

    /// How many handlers `owner` has across every registered domain.
    inline usz handlers_owned_by(owner_id owner) {
        usz total = 0;

        for (handler_domain* domain : detail::handler_domains) {
            if (domain != nullptr)
                total += domain->count_owner(owner);
        }

        return total;
    }

    /// Drop every handler owned by `owner`.  True when none remain.
    inline bool uninstall_handlers(owner_id owner) {
        for (handler_domain* domain : detail::handler_domains) {
            if (domain != nullptr)
                domain->uninstall_owner(owner);
        }

        return handlers_owned_by(owner) == 0;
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

        /// What a lookup returns: the entry to call and the owner that must
        /// stay distinguishable until it is uninstalled.
        struct reference {
            const descriptor* value = nullptr;
            owner_id          owner = kernel_owner;

            constexpr explicit operator bool() const {
                return value != nullptr;
            }
        };

        /// Add `value` under `owner` when its id and entry are valid, the id is
        /// unused and a slot is free.
        constexpr bool install(const descriptor& value, owner_id owner = kernel_owner) {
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
                _owners[index]  = owner;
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
                _owners[index]  = kernel_owner;
                _used[index]    = false;

                return true;
            }

            return false;
        }

        /// Drop every handler installed under `owner`; returns how many.
        constexpr usz uninstall_owner(owner_id owner) {
            usz removed = 0;

            for (usz index = 0; index < Capacity; ++index) {
                if (!_used[index] || _owners[index] != owner)
                    continue;

                _entries[index] = {};
                _owners[index]  = kernel_owner;
                _used[index]    = false;

                ++removed;
            }

            return removed;
        }

        constexpr usz count_owner(owner_id owner) const {
            usz total = 0;

            for (usz index = 0; index < Capacity; ++index) {
                if (_used[index] && _owners[index] == owner)
                    ++total;
            }

            return total;
        }

        /// The handler installed for `id`, or an empty reference.
        constexpr reference find(id_type id) const {
            for (usz index = 0; index < Capacity; ++index) {
                if (_used[index] && _entries[index].id == id)
                    return {&_entries[index], _owners[index]};
            }

            return {};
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
        owner_id   _owners[Capacity]{};
        bool       _used[Capacity]{};
    };

    /// Dense handler table indexed by `Domain::slot(id)`.
    ///
    /// Domains with a dense id space (syscalls, AIO opcodes) use this instead
    /// of the sparse registry: one flat array, O(1) lookup, optional
    /// completeness.  The domain provides `capacity`, `slot()`, `complete`,
    /// `valid_id()` and `valid_entry()`.
    template <typename Domain>
    class handler_table {
        public:
        using descriptor = handler_descriptor<Domain>;
        using id_type    = typename Domain::id_type;

        static constexpr usz capacity = Domain::capacity;

        /// Install one descriptor.  False when the id is invalid, the entry
        /// is malformed or the slot is already taken.
        constexpr bool install(const descriptor& value) {
            if (!Domain::valid_id(value.id) || !Domain::valid_entry(value.entry))
                return false;

            const usz slot = Domain::slot(value.id);

            if (slot >= capacity || _used[slot])
                return false;

            _entries[slot] = value;
            _used[slot]    = true;

            return true;
        }

        /// Install a whole manifest.  A closed domain additionally requires
        /// every slot.  A failed manifest leaves the table empty.
        constexpr bool build(const descriptor* entries, usz count) {
            if (entries == nullptr && count != 0)
                return false;

            for (usz index = 0; index < count; ++index) {
                if (!install(entries[index])) {
                    clear();

                    return false;
                }
            }

            if constexpr (Domain::complete) {
                for (bool used : _used) {
                    if (!used) {
                        clear();

                        return false;
                    }
                }
            }

            _ready = true;

            return true;
        }

        /// Mark the table usable after direct install() calls (host tests
        /// that bypass link-section discovery).
        constexpr void seal() {
            _ready = true;
        }

        constexpr void clear() {
            for (usz index = 0; index < capacity; ++index) {
                _entries[index] = {};
                _used[index]    = false;
            }

            _ready = false;
        }

        constexpr const descriptor* find(id_type id) const {
            const usz slot = Domain::slot(id);

            return slot < capacity && _used[slot] ? &_entries[slot] : nullptr;
        }

        constexpr bool ready() const {
            return _ready;
        }

        constexpr usz size() const {
            usz total = 0;

            for (bool used : _used) {
                if (used)
                    ++total;
            }

            return total;
        }

        private:
        descriptor _entries[capacity]{};
        bool       _used[capacity]{};
        bool       _ready = false;
    };
} // namespace astia::core
