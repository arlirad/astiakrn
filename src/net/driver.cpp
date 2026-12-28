#include <astia/core/spinlock.hpp>
#include <astia/error.hpp>
#include <astia/log.hpp>
#include <astia/net/bus.hpp>
#include <astia/net/driver.hpp>
#include <astia/net/events.hpp>
#include <astia/net/neighbour.hpp>
#include <astia/net/registry.hpp>
#include <astia/net/route.hpp>

#include "state.hpp"

namespace astia::net {
    constexpr u32 max_drivers  = 8;
    constexpr u32 max_bindings = 32;

    struct driver_state {
        struct binding {
            mm::shptr<netdev> device{};
            mm::shptr<link>   value{};
            driver*           owner        = nullptr;
            u32               driver_index = max_drivers;
        };

        /// One registration plus the callbacks currently executing against it.
        /// A retired slot stays addressable until its last lease drops so the
        /// deferred teardown runs while the driver's image is still mapped.
        struct driver_slot {
            driver*      value = nullptr;
            driver_owner owner{};
            u32          inflight = 0;
            bool         retired  = false;
        };

        binding               bindings[max_bindings]{};
        driver_slot           drivers[max_drivers]{};
        core::spinlock        lock;
        driver_lifetime_hooks hooks{};
    };

    namespace {
        using logs = log::context<"net">;

        using binding     = driver_state::binding;
        using driver_slot = driver_state::driver_slot;

        driver_state& driver_service() {
            return detail::owned_state<driver_state>();
        }

        auto& drivers() {
            return driver_service().drivers;
        }

        auto& bindings() {
            return driver_service().bindings;
        }

        core::spinlock& bus_lock() {
            return driver_service().lock;
        }

        driver_lifetime_hooks& lifetime_hooks() {
            return driver_service().hooks;
        }

        registry& device_registry() {
            return *di::current().resolve<registry>();
        }

        bool retain_owner(const driver_owner& owner) {
            if (!owner.module || lifetime_hooks().acquire == nullptr)
                return true;

            return lifetime_hooks().acquire(owner);
        }

        void drop_owner(const driver_owner& owner) {
            if (owner.module && lifetime_hooks().release != nullptr)
                lifetime_hooks().release(owner);
        }

        driver_slot* find_slot_locked(driver& value) {
            for (driver_slot& slot : drivers()) {
                if (slot.value == &value)
                    return &slot;
            }

            return nullptr;
        }

        u32 slot_index(const driver_slot* slot) {
            return static_cast<u32>(slot - drivers());
        }

        binding* find_binding_locked(netdev& device) {
            for (binding& value : bindings()) {
                if (value.device.get() == &device)
                    return &value;
            }

            return nullptr;
        }

        struct retirement {
            binding  removed[max_bindings]{};
            link_ref unbound[max_bindings]{};
            u32      count = 0;
        };

        /// Detaches and invalidates a binding while the bus lock is held.
        /// Returns the handle holders may still reference; its generation is
        /// withdrawn before the driver is allowed to destroy the link.
        link_ref detach_locked(binding& entry) {
            if (!entry.value)
                return {};

            const link_ref handle = link_ref::of(*entry.value.get());

            entry.value->invalidate_identity();

            if (entry.device && entry.device->attached() == entry.value.get())
                entry.device->detach();

            return handle;
        }

        void retire_bindings_locked(driver* value, u32 index, retirement& out) {
            for (binding& entry : bindings()) {
                if (entry.owner != value || entry.driver_index != index)
                    continue;

                const link_ref handle = detach_locked(entry);

                out.unbound[out.count] = handle;
                out.removed[out.count] = entry;

                ++out.count;

                entry = {};
            }
        }

        void destroy_retired(retirement& out, driver* value) {
            for (u32 i = 0; i < out.count; ++i) {
                if (!out.removed[i].value)
                    continue;

                const link_ref handle = out.unbound[i];

                events::link_unbound::emit(handle);
                forget(handle);

                if (out.removed[i].device)
                    forget_routes(
                        device_registry().index_of(*out.removed[i].device.get()));

                value->destroy_now(*out.removed[i].value.get());
            }
        }

        /// Holds one in-flight callback reference for a registration.  The
        /// module reference (when the module layer installed its hooks) is
        /// acquired before any driver text runs and released after the last
        /// deferred teardown callback, so unload waits for the whole lease.
        class driver_lease final {
            public:
            driver_lease()                               = default;
            driver_lease(const driver_lease&)            = delete;
            driver_lease& operator=(const driver_lease&) = delete;

            ~driver_lease() {
                release();
            }

            bool acquire(u32 index, driver* expected) {
                driver_owner owner{};

                {
                    core::spinlock_guard guard(bus_lock());

                    const driver_slot& slot = drivers()[index];

                    if (slot.value != expected || slot.retired)
                        return false;

                    owner = slot.owner;
                }

                if (!retain_owner(owner))
                    return false;

                {
                    core::spinlock_guard guard(bus_lock());

                    driver_slot& slot = drivers()[index];

                    if (slot.value == expected && !slot.retired) {
                        ++slot.inflight;

                        _index  = index;
                        _driver = expected;
                        _owner  = owner;
                        _held   = true;

                        return true;
                    }
                }

                drop_owner(owner);

                return false;
            }

            /// Adopts a reference the caller retained and accounted (unbind
            /// resolves the owner before touching the binding table).
            void adopt(u32 index, driver* value, const driver_owner& owner) {
                _index  = index;
                _driver = value;
                _owner  = owner;
                _held   = true;
            }

            u32 index() const {
                return _index;
            }

            void release() {
                if (_index == max_drivers)
                    return;

                retirement removed{};

                bool finalize = false;

                {
                    core::spinlock_guard guard(bus_lock());

                    driver_slot& slot = drivers()[_index];

                    if (slot.value == _driver) {
                        if (slot.inflight > 0)
                            --slot.inflight;

                        if (slot.retired && slot.inflight == 0) {
                            retire_bindings_locked(_driver, _index, removed);

                            slot     = {};
                            finalize = true;
                        }
                    }
                }

                if (finalize)
                    destroy_retired(removed, _driver);

                if (_held)
                    drop_owner(_owner);

                _index  = max_drivers;
                _driver = nullptr;
                _owner  = {};
                _held   = false;
            }

            private:
            u32          _index  = max_drivers;
            driver*      _driver = nullptr;
            driver_owner _owner{};
            bool         _held = false;
        };
    } // namespace

    void set_driver_lifetime_hooks(const driver_lifetime_hooks& hooks) {
        lifetime_hooks() = hooks;
    }

    core::task<bool> bus::bind(netdev& device) {
        bool tried[max_drivers]{};

        while (true) {
            driver* selected = nullptr;

            u32 index = max_drivers;

            {
                core::spinlock_guard guard(bus_lock());

                if (find_binding_locked(device) != nullptr ||
                    device.attached() != nullptr)
                    co_return true;

                for (u32 i = 0; i < max_drivers; ++i) {
                    if (drivers()[i].value == nullptr || drivers()[i].retired || tried[i])
                        continue;

                    tried[i] = true;
                    selected = drivers()[i].value;
                    index    = i;

                    break;
                }
            }

            if (selected == nullptr)
                co_return false;

            driver_lease lease;

            if (!lease.acquire(index, selected))
                continue;

            if (!selected->match(device)) {
                lease.release();

                continue;
            }

            auto reference      = mm::shptr<netdev>::borrowed(&device);
            auto created_result = co_await selected->create(device, reference);

            if (!created_result.has_value || !created_result.value) {
                lease.release();

                continue;
            }

            mm::shptr<link> created = created_result.value;

            bool stored = false;

            {
                core::spinlock_guard guard(bus_lock());

                driver_slot& slot = drivers()[lease.index()];

                // Another bind may have won while this driver was creating
                // its link, or the driver may have been unregistered.  In
                // either case the created link must not be published.
                if (slot.value == selected && !slot.retired &&
                    find_binding_locked(device) == nullptr &&
                    device.attached() == nullptr && created->reidentify() &&
                    device.attach(created)) {
                    for (binding& value : bindings()) {
                        if (value.device)
                            continue;

                        value.device       = reference;
                        value.value        = created;
                        value.owner        = selected;
                        value.driver_index = lease.index();
                        stored             = true;

                        break;
                    }

                    if (!stored)
                        device.detach();
                }
            }

            if (!stored) {
                co_await selected->destroy(*created.get());

                lease.release();

                co_return false;
            }

            events::link_bound::emit(*created.get());

            logs::info("%s attached flags=0x%x", device.name(), device.link_flags());

            lease.release();

            co_return true;
        }
    }

    core::task<void> bus::unbind(netdev& device) {
        binding      removed{};
        driver_owner owner{};
        link_ref     unbound{};

        u32 index           = max_drivers;
        u32 interface_index = device_registry().index_of(device);

        {
            core::spinlock_guard guard(bus_lock());

            binding* value = find_binding_locked(device);

            if (value == nullptr || value->driver_index >= max_drivers)
                co_return error_t::enoent;

            removed = *value;
            owner   = drivers()[value->driver_index].owner;
            index   = value->driver_index;
        }

        if (removed.owner == nullptr || index >= max_drivers || !retain_owner(owner))
            co_return error_t::ebusy;

        driver_lease lease;

        bool taken = false;

        {
            core::spinlock_guard guard(bus_lock());

            binding* value = find_binding_locked(device);

            if (value != nullptr && value->owner == removed.owner &&
                value->driver_index == index &&
                value->value.get() == removed.value.get()) {
                driver_slot& slot = drivers()[index];

                if (slot.value == removed.owner) {
                    unbound = detach_locked(*value);

                    *value = {};

                    ++slot.inflight;

                    lease.adopt(index, removed.owner, owner);

                    taken = true;
                }
            }
        }

        if (!taken) {
            drop_owner(owner);

            co_return error_t::enoent;
        }

        if (removed.value) {
            events::link_unbound::emit(unbound);
            forget(unbound);
            forget_routes(interface_index);

            co_await removed.owner->destroy(*removed.value.get());
        }

        lease.release();

        co_return error_t::enone;
    }

    core::task<void> bus::bind_all() {
        registry& devices_registry = device_registry();

        for (u32 i = 0; i < devices_registry.count(); ++i) {
            netdev* device = devices_registry.at(i);
            if (device == nullptr)
                continue;

            if (!co_await bind(*device))
                logs::error("%s: no driver bound", device->name());
        }

        co_return error_t::enone;
    }

    core::task<bool> register_driver(driver& value) {
        {
            core::spinlock_guard guard(bus_lock());

            if (find_slot_locked(value) != nullptr)
                co_return true;

            bool stored = false;

            for (driver_slot& slot : drivers()) {
                if (slot.value != nullptr)
                    continue;

                slot.value    = &value;
                slot.owner    = lifetime_hooks().resolve != nullptr
                                    ? lifetime_hooks().resolve()
                                    : driver_owner{};
                slot.inflight = 0;
                slot.retired  = false;
                stored        = true;

                break;
            }

            if (!stored)
                co_return false;
        }

        co_await bus::bind_all();

        co_return true;
    }

    void unregister_driver_now(driver& value) {
        retirement removed{};

        bool finalize = false;

        {
            core::spinlock_guard guard(bus_lock());

            driver_slot* slot = find_slot_locked(value);

            if (slot == nullptr)
                return;

            slot->retired = true;

            // An in-flight callback still owns the driver.  Keep the slot
            // addressable; its last lease drains the bindings below.
            if (slot->inflight != 0)
                return;

            retire_bindings_locked(&value, slot_index(slot), removed);

            *slot    = {};
            finalize = true;
        }

        if (finalize)
            destroy_retired(removed, &value);
    }
} // namespace astia::net
