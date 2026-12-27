#include <astia/api/errno.h>
#include <astia/dev/driver.hpp>
#include <astia/error.hpp>
#include <astia/hw/device_event.hpp>

// Hardware-layer implementation.
namespace astia::hw {
    namespace {
        owner_resolver       owner_hook = nullptr;
        owner_lifetime_hooks lifetime_hooks{};

        device_event_listener device_listeners[device_event_listener_capacity]{};

        void publish_device_event(const device_event& value) {
            for (device_event_listener listener : device_listeners) {
                if (listener != nullptr)
                    listener(value);
            }
        }

        bool retain_owner_token(owner_id owner, void** token) {
            if (token == nullptr)
                return false;

            *token = nullptr;

            if (owner == kernel_owner)
                return true;

            if (lifetime_hooks.retain == nullptr)
                return false;

            return lifetime_hooks.retain(owner, token);
        }

        void release_owner_token(void* token) {
            if (token != nullptr && lifetime_hooks.release != nullptr)
                lifetime_hooks.release(token);
        }

        i64 validate_registration(driver& value, u32 resources) {
            if (value.name() == nullptr || value.name()[0] == '\0')
                return -EINVAL;

            if (resources == 0 || (resources & ~driver_resource_supported) != 0)
                return -EINVAL;

            return 0;
        }

        i64 task_error(const optional<i64>& value) {
            return value ? value.value : error_errno(value.error);
        }
    } // namespace

    void set_owner_resolver(owner_resolver resolver) {
        owner_hook = resolver;
    }

    owner_id current_owner() {
        return owner_hook != nullptr ? owner_hook() : kernel_owner;
    }

    void set_owner_lifetime_hooks(const owner_lifetime_hooks& hooks) {
        lifetime_hooks = hooks;
    }

    bool retain_owner(owner_id owner, void** token) {
        return retain_owner_token(owner, token);
    }

    void release_owner(void* token) {
        release_owner_token(token);
    }

    optional<resource_handle> resource_scope::acquire(driver_resource  kind,
                                                      resource_release release) {
        if (_registry == nullptr)
            return error_t::enoent;

        return _registry->acquire_resource(_binding, kind, release);
    }

    bool resource_scope::release(resource_handle handle) {
        if (_registry == nullptr || handle.binding != _binding.slot)
            return false;

        return _registry->release_resource(handle);
    }

    bool resource_scope::owns(resource_handle handle) const {
        return _registry != nullptr && handle.binding == _binding.slot &&
               _registry->resource_valid(handle);
    }

    u32 resource_scope::count() const {
        return _registry != nullptr ? _registry->resources_held(_binding) : 0;
    }

    u32 driver_registry::resource_teardown_rank(driver_resource kind) {
        // Stop taking new work first, drain outstanding operations while the
        // IRQ can still complete them, then quiesce the interrupt, then give
        // back memory the device could still reach.
        switch (kind) {
        case driver_resource_device_file:
            return 0;
        case driver_resource_async:
            return 1;
        case driver_resource_irq:
            return 2;
        case driver_resource_msix:
            return 3;
        case driver_resource_dma:
            return 4;
        case driver_resource_mmio:
            return 5;
        }

        return 6;
    }

    optional<resource_handle>
    driver_registry::acquire_resource(device_handle binding_value, driver_resource kind,
                                      resource_release release) {
        const u32 kind_bit = static_cast<u32>(kind);

        if (release.release == nullptr || kind_bit == 0 ||
            (kind_bit & (kind_bit - 1)) != 0 ||
            (kind_bit & ~driver_resource_supported) != 0)
            return error_t::einval;

        core::spinlock_guard guard(_lock);

        binding* item = binding_for(binding_value);

        if (item == nullptr || item->resources_tearing_down)
            return error_t::enoent;

        if (item->state != binding_state::claiming && item->state != binding_state::bound)
            return error_t::enoent;

        registration* owner = registration_for(item->driver);
        if (owner == nullptr)
            return error_t::enoent;

        if ((owner->resources & kind_bit) == 0)
            return error_t::eperm;

        for (u32 i = 0; i < max_resources_per_binding; ++i) {
            resource_entry& entry = item->resources[i];

            if (entry.used)
                continue;

            ++entry.generation;

            entry.kind    = kind;
            entry.release = release;
            entry.order   = ++item->next_resource_order;
            entry.used    = true;

            ++item->resource_count;

            return resource_handle{binding_value.slot, i, entry.generation};
        }

        return error_t::enospc;
    }

    bool driver_registry::release_resource(resource_handle handle) {
        resource_release release{};

        {
            core::spinlock_guard guard(_lock);

            binding* item = binding_for(device_handle{handle.binding});

            if (item == nullptr || handle.index >= max_resources_per_binding)
                return false;

            resource_entry& entry = item->resources[handle.index];

            if (!entry.used || entry.generation != handle.generation)
                return false;

            release = entry.release;

            entry.release = {};
            entry.used    = false;

            ++entry.generation;

            --item->resource_count;
        }

        if (release.release != nullptr)
            release.release(release.context);

        return true;
    }

    bool driver_registry::resource_valid(resource_handle handle) const {
        core::spinlock_guard guard(_lock);

        const binding* item = binding_for(device_handle{handle.binding});

        if (item == nullptr || handle.index >= max_resources_per_binding)
            return false;

        const resource_entry& entry = item->resources[handle.index];

        return entry.used && entry.generation == handle.generation;
    }

    u32 driver_registry::resources_held(device_handle value) const {
        core::spinlock_guard guard(_lock);

        const binding* item = binding_for(value);

        return item != nullptr ? item->resource_count : 0;
    }

    void driver_registry::release_resources(binding& value) {
        struct pending_release {
            resource_release release{};
            driver_resource  kind  = driver_resource_irq;
            u32              order = 0;
        };

        pending_release items[max_resources_per_binding];

        u32 count = 0;

        {
            core::spinlock_guard guard(_lock);

            if (value.resources_tearing_down)
                return;

            value.resources_tearing_down = true;

            for (resource_entry& entry : value.resources) {
                if (!entry.used)
                    continue;

                items[count].release = entry.release;
                items[count].kind    = entry.kind;
                items[count].order   = entry.order;

                ++count;

                entry.release = {};
                entry.used    = false;

                ++entry.generation;
            }

            value.resource_count = 0;
        }

        // Selection sort: class rank ascending, acquisition order descending
        // within a class.
        for (u32 i = 0; i < count; ++i) {
            u32 best = i;

            for (u32 j = i + 1; j < count; ++j) {
                const u32 best_rank = resource_teardown_rank(items[best].kind);
                const u32 j_rank    = resource_teardown_rank(items[j].kind);

                if (j_rank < best_rank ||
                    (j_rank == best_rank && items[j].order > items[best].order))
                    best = j;
            }

            if (best != i) {
                const pending_release swap = items[i];

                items[i]    = items[best];
                items[best] = swap;
            }
        }

        for (u32 i = 0; i < count; ++i) {
            if (items[i].release.release != nullptr)
                items[i].release.release(items[i].release.context);
        }

        // The binding may be reused (a failed probe tries the next candidate),
        // so accept acquisitions again once the hooks have run.
        core::spinlock_guard guard(_lock);

        value.resources_tearing_down = false;
    }

    driver_registry::registration_reference::~registration_reference() {
        release();
    }

    i64 driver_registry::registration_reference::acquire(driver_registry& registry,
                                                         driver_handle    value) {
        release();

        owner_id owner{};

        {
            core::spinlock_guard guard(registry._lock);

            registration* item = registry.registration_for(value);
            if (item == nullptr)
                return -ENOENT;

            ++item->active_leases;

            _registry = &registry;
            _item     = item;
            owner     = item->owner;
        }

        void* token = nullptr;

        if (!retain_owner_token(owner, &token)) {
            release();

            return -EBUSY;
        }

        _token = token;

        return 0;
    }

    void driver_registry::registration_reference::release() {
        if (_item == nullptr)
            return;

        {
            core::spinlock_guard guard(_registry->_lock);

            if (_item->active_leases > 0)
                --_item->active_leases;
        }

        void* token = _token;

        _registry = nullptr;
        _item     = nullptr;
        _token    = nullptr;

        release_owner_token(token);
    }

    u32 driver_registry::take_driver_slot() {
        for (u32 i = 0; i < max_drivers; ++i) {
            if (!_drivers[i].used)
                return i;
        }

        return max_drivers;
    }

    u32 driver_registry::take_device_slot() {
        for (u32 i = 0; i < max_devices; ++i) {
            if (_bindings[i].state == binding_state::free)
                return i;
        }

        return max_devices;
    }

    driver_registry::registration*
    driver_registry::registration_for(driver_handle value) {
        if (!value.valid() || value.slot > max_drivers)
            return nullptr;

        registration& item = _drivers[value.slot - 1];

        return item.used ? &item : nullptr;
    }

    const driver_registry::registration*
    driver_registry::registration_for(driver_handle value) const {
        if (!value.valid() || value.slot > max_drivers)
            return nullptr;

        const registration& item = _drivers[value.slot - 1];

        return item.used ? &item : nullptr;
    }

    driver_registry::binding* driver_registry::binding_for(device_handle value) {
        if (!value.valid() || value.slot > max_devices)
            return nullptr;

        binding& item = _bindings[value.slot - 1];

        return item.state != binding_state::free ? &item : nullptr;
    }

    const driver_registry::binding*
    driver_registry::binding_for(device_handle value) const {
        if (!value.valid() || value.slot > max_devices)
            return nullptr;

        const binding& item = _bindings[value.slot - 1];

        return item.state != binding_state::free ? &item : nullptr;
    }

    bool driver_registry::binding_is_bound(const binding& value) const {
        core::spinlock_guard guard(_lock);

        return value.state == binding_state::bound;
    }

    bool driver_registry::binding_is_owned_by(const binding& value,
                                              owner_id       owner) const {
        core::spinlock_guard guard(_lock);

        return value.state == binding_state::bound && value.owner == owner;
    }

    driver_registry::binding_claim::~binding_claim() {
        release();
    }

    i64 driver_registry::binding_claim::acquire(driver_registry&              registry,
                                                const mm::shptr<device_info>& device) {
        release();

        core::spinlock_guard guard(registry._lock);

        for (u32 i = 0; i < driver_registry::max_devices; ++i) {
            const binding& item = registry._bindings[i];

            if (item.state != binding_state::free && item.device->equals(*device))
                return -EEXIST;
        }

        const u32 slot = registry.take_device_slot();

        if (slot == driver_registry::max_devices)
            return -ENOSPC;

        binding& item = registry._bindings[slot];

        item.driver                 = {};
        item.handle                 = device_handle{slot + 1};
        item.owner                  = kernel_owner;
        item.device                 = device;
        item.product                = {};
        item.state                  = binding_state::claiming;
        item.resource_count         = 0;
        item.next_resource_order    = 0;
        item.resources_tearing_down = false;

        ++registry._device_count;

        _registry = &registry;
        _item     = &item;

        return 0;
    }

    void driver_registry::binding_claim::select(driver_handle value, owner_id owner) {
        if (_item == nullptr)
            return;

        core::spinlock_guard guard(_registry->_lock);

        if (_item->state != binding_state::claiming)
            return;

        _item->driver = value;
        _item->owner  = owner;
    }

    void driver_registry::binding_claim::deselect() {
        if (_item == nullptr)
            return;

        core::spinlock_guard guard(_registry->_lock);

        if (_item->state != binding_state::claiming)
            return;

        _item->driver = {};
        _item->owner  = kernel_owner;
    }

    bool driver_registry::binding_claim::commit(driver_handle value, owner_id owner,
                                                product_handle& product,
                                                device_handle&  out) {
        if (_item == nullptr)
            return false;

        core::spinlock_guard guard(_registry->_lock);

        if (_item->state != binding_state::claiming)
            return false;

        _item->driver  = value;
        _item->owner   = owner;
        _item->product = static_cast<product_handle&&>(product);
        _item->state   = binding_state::bound;

        out = _item->handle;

        _registry = nullptr;
        _item     = nullptr;

        return true;
    }

    void driver_registry::binding_claim::release() {
        if (_item == nullptr)
            return;

        // A destroyed bind task can drop the claim while the driver's probe
        // frame is already gone; tracked resources are released through
        // driver-owned hooks only.
        _registry->release_resources(*_item);

        {
            core::spinlock_guard guard(_registry->_lock);

            if (_item->state == binding_state::claiming) {
                _item->driver                 = {};
                _item->handle                 = {};
                _item->owner                  = {};
                _item->device                 = {};
                _item->product                = {};
                _item->state                  = binding_state::free;
                _item->resource_count         = 0;
                _item->next_resource_order    = 0;
                _item->resources_tearing_down = false;

                --_registry->_device_count;
            }
        }

        _registry = nullptr;
        _item     = nullptr;
    }

    void driver_registry::finish_binding(binding& value, product_handle& product,
                                         mm::shptr<device_info>& device) {
        core::spinlock_guard guard(_lock);

        product = static_cast<product_handle&&>(value.product);
        device  = static_cast<mm::shptr<device_info>&&>(value.device);

        value.driver                 = {};
        value.handle                 = {};
        value.owner                  = {};
        value.state                  = binding_state::free;
        value.resource_count         = 0;
        value.next_resource_order    = 0;
        value.resources_tearing_down = false;

        --_device_count;
    }

    void driver_registry::restore_binding(binding& value) {
        core::spinlock_guard guard(_lock);

        if (value.state == binding_state::detaching)
            value.state = binding_state::bound;
    }

    i64 driver_registry::register_driver(driver& value, driver_handle& out,
                                         owner_id owner, u32 resources) {
        out = {};

        const i64 validation = validate_registration(value, resources);
        if (validation < 0)
            return validation;

        for (u32 i = 0; i < max_drivers; ++i) {
            if (_drivers[i].used && _drivers[i].value == &value)
                return -EEXIST;
        }

        if (owner == kernel_owner)
            owner = current_owner();

        const u32 slot = take_driver_slot();
        if (slot == max_drivers)
            return -ENOSPC;

        registration& item = _drivers[slot];

        item.value     = &value;
        item.owner     = owner;
        item.resources = resources;
        item.used      = true;

        // Driver callbacks execute from the registry, not from the module
        // entrypoint, so remember the owner on the driver for image references
        // taken by probe() and friends.
        value._owner = owner;

        ++_driver_count;

        out = driver_handle{slot + 1};

        return 0;
    }

    i64 driver_registry::unregister_driver(driver_handle value) {
        core::spinlock_guard guard(_lock);

        registration* item = registration_for(value);
        if (item == nullptr)
            return -ENOENT;

        if (item->active_leases != 0)
            return -EBUSY;

        for (u32 i = 0; i < max_devices; ++i) {
            if (_bindings[i].state != binding_state::free && _bindings[i].driver == value)
                return -EBUSY;
        }

        item->value         = nullptr;
        item->resources     = 0;
        item->active_leases = 0;
        item->owner         = {};
        item->used          = false;

        --_driver_count;

        return 0;
    }

    u32 driver_registry::registrations_owned_by(owner_id owner) const {
        core::spinlock_guard guard(_lock);

        u32 count = 0;

        for (const registration& item : _drivers) {
            if (item.used && item.owner == owner)
                ++count;
        }

        return count;
    }

    i64 driver_registry::unregister_owner(owner_id owner) {
        if (owner == kernel_owner)
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        for (u32 i = 0; i < max_drivers; ++i) {
            const registration& item = _drivers[i];

            if (!item.used || item.owner != owner)
                continue;

            if (item.active_leases != 0 ||
                registration_is_bound_locked(driver_handle{i + 1}))
                return -EBUSY;
        }

        i64 released = 0;

        for (registration& item : _drivers) {
            if (!item.used || item.owner != owner)
                continue;

            item = {};

            --_driver_count;
            ++released;
        }

        return released;
    }

    bool driver_registry::registration_is_bound_locked(driver_handle value) const {
        for (const binding& item : _bindings) {
            if (item.state != binding_state::free && item.driver == value)
                return true;
        }

        return false;
    }

    void driver_registry::prune_pending_locked() {
        u32 kept = 0;

        for (u32 index = 0; index < _pending_count; ++index) {
            if (_pending[index].expired())
                continue;

            if (kept != index)
                _pending[kept] = static_cast<mm::shweak<device_info>&&>(_pending[index]);

            ++kept;
        }

        for (u32 index = kept; index < _pending_count; ++index) {
            _pending[index] = {};
        }

        _pending_count = kept;
    }

    void driver_registry::remember_pending_locked(mm::shptr<device_info> device) {
        if (!device)
            return;

        prune_pending_locked();

        for (u32 index = 0; index < _pending_count; ++index) {
            const mm::shptr<device_info> entry = _pending[index].lock();

            if (entry && entry->equals(*device))
                return;
        }

        if (_pending_count == max_devices)
            return;

        _pending[_pending_count++] = device.weak();
    }

    bool driver_registry::forget_pending_locked(const mm::shptr<device_info>& device) {
        if (!device)
            return false;

        for (u32 index = 0; index < _pending_count; ++index) {
            const mm::shptr<device_info> entry = _pending[index].lock();

            if (!entry || !entry->equals(*device))
                continue;

            for (u32 next = index; next + 1 < _pending_count; ++next) {
                _pending[next] =
                    static_cast<mm::shweak<device_info>&&>(_pending[next + 1]);
            }

            _pending[_pending_count - 1] = {};

            --_pending_count;

            return true;
        }

        return false;
    }

    core::task<i64> driver_registry::bind_device(mm::shptr<device_info> device,
                                                 device_handle&         out) {
        out = {};

        if (!device)
            co_return -EINVAL;

        binding_claim claim;

        const i64 claimed = claim.acquire(*this, device);
        if (claimed < 0) {
            if (claimed == -EEXIST) {
                core::spinlock_guard guard(_lock);

                (void) forget_pending_locked(device);
            }

            co_return claimed;
        }

        resource_scope scope(*this, claim.handle());

        i64 last_error = -ENODEV;

        for (u32 i = 0; i < max_drivers; ++i) {
            registration_reference lease;

            const i64 leased = lease.acquire(*this, driver_handle{i + 1});

            if (leased == -ENOENT)
                continue;

            if (leased < 0) {
                last_error = leased;

                continue;
            }

            driver& value = *lease.value();

            if (_context != nullptr)
                value.bind_context(*_context);

            if (!value.match(*device))
                continue;

            claim.select(driver_handle{i + 1}, lease.owner());

            const i64 probed = task_error(co_await value.probe(*device, scope));
            if (probed < 0) {
                if (claim.item() != nullptr)
                    release_resources(*claim.item());

                claim.deselect();

                last_error = probed;

                continue;
            }

            const i64 started = task_error(co_await value.start(*device, scope));
            if (started < 0) {
                (void) co_await value.stop(*device, scope);
                (void) co_await value.remove(*device, scope);

                if (claim.item() != nullptr)
                    release_resources(*claim.item());

                co_return started;
            }

            product_handle product = value.publish(*device);

            if (!claim.commit(driver_handle{i + 1}, lease.owner(), product, out)) {
                (void) co_await value.stop(*device, scope);
                (void) co_await value.remove(*device, scope);

                if (claim.item() != nullptr)
                    release_resources(*claim.item());

                co_return -ENOSPC;
            }

            {
                core::spinlock_guard guard(_lock);

                (void) forget_pending_locked(device);
            }

            co_return 0;
        }

        // No driver took the device: release the claim before running
        // listeners, which may take their own locks or load a driver.
        claim.release();

        if (last_error == -ENODEV) {
            {
                core::spinlock_guard guard(_lock);

                remember_pending_locked(device);
            }

            publish_device_event({device_event_kind::available, device.get()});
        }

        co_return last_error;
    }

    core::task<i64> driver_registry::rebind_pending() {
        mm::shptr<device_info> devices[max_devices]{};

        u32 count = 0;

        {
            core::spinlock_guard guard(_lock);

            prune_pending_locked();

            for (u32 index = 0; index < _pending_count; ++index) {
                mm::shptr<device_info> entry = _pending[index].lock();
                if (entry)
                    devices[count++] = static_cast<mm::shptr<device_info>&&>(entry);
            }
        }

        i64 bound = 0;

        for (u32 index = 0; index < count; ++index) {
            device_handle handle{};

            const i64 result = task_error(co_await bind_device(
                static_cast<mm::shptr<device_info>&&>(devices[index]), handle));

            if (result == 0)
                ++bound;
            else if (result != -ENODEV && result != -EEXIST && result != -EBUSY)
                co_return result;
        }

        co_return bound;
    }

    u32 driver_registry::pending_count() const {
        core::spinlock_guard guard(_lock);

        return _pending_count;
    }

    core::task<i64> driver_registry::release_binding(binding& value) {
        i64 claim_error = 0;

        {
            core::spinlock_guard guard(_lock);

            if (value.state == binding_state::detaching)
                claim_error = -EBUSY;
            else if (value.state == binding_state::bound)
                value.state = binding_state::detaching;
            else
                claim_error = -ENOENT;
        }

        if (claim_error < 0)
            co_return claim_error;

        resource_scope scope(*this, value.handle);

        registration* item = registration_for(value.driver);
        if (item != nullptr) {
            (void) co_await item->value->stop(*value.device, scope);

            const error_t removed = co_await item->value->remove(*value.device, scope);

            if (removed != error_t::enone) {
                restore_binding(value);

                co_return error_errno(removed);
            }
        }

        release_resources(value);

        product_handle         product;
        mm::shptr<device_info> device;

        finish_binding(value, product, device);

        co_return 0;
    }

    core::task<i64> driver_registry::release_bindings(release_scope scope,
                                                      owner_id      owner) {
        i64 released = 0;

        for (u32 i = max_devices; i != 0; --i) {
            binding& item = _bindings[i - 1];

            bool selected = binding_is_bound(item);

            if (scope == release_scope::owner)
                selected = binding_is_owned_by(item, owner);

            if (!selected)
                continue;

            const i64 result = task_error(co_await release_binding(item));

            if (result == -ENOENT)
                continue;

            if (result < 0)
                co_return result;

            ++released;
        }

        co_return released;
    }

    core::task<i64> driver_registry::unbind(device_handle value) {
        binding* item = binding_for(value);
        if (item == nullptr)
            co_return -ENOENT;

        const i64 released = task_error(co_await release_binding(*item));

        co_return released < 0 ? released : 0;
    }

    core::task<i64> driver_registry::unbind_owner(owner_id owner) {
        co_return task_error(co_await release_bindings(release_scope::owner, owner));
    }

    core::task<i64> driver_registry::unbind_all() {
        co_return task_error(co_await release_bindings(release_scope::all));
    }

    bool driver_registry::valid(driver_handle value) const {
        return registration_for(value) != nullptr;
    }

    bool driver_registry::valid(device_handle value) const {
        return binding_for(value) != nullptr;
    }

    owner_id driver_registry::owner_of(device_handle value) const {
        const binding* item = binding_for(value);

        return item == nullptr ? kernel_owner : item->owner;
    }

    bool driver_registry::driver_of(device_handle value, driver_handle& out) const {
        const binding* item = binding_for(value);
        if (item == nullptr) {
            out = {};

            return false;
        }

        out = item->driver;

        return true;
    }

    u32 driver_registry::devices_owned_by(owner_id owner) const {
        u32 count = 0;

        for (u32 i = 0; i < max_devices; ++i) {
            if (_bindings[i].state != binding_state::free && _bindings[i].owner == owner)
                ++count;
        }

        return count;
    }

    core::task<bool> driver_registry::selftests() {
        for (u32 i = 0; i < max_drivers; ++i) {
            registration_reference lease;

            const i64 leased = lease.acquire(*this, driver_handle{i + 1});

            if (leased == -ENOENT)
                continue;

            if (leased < 0)
                co_return false;

            auto result = co_await lease.value()->selftest();

            if (!result || !result.value)
                co_return false;
        }

        co_return true;
    }

    driver_registry& drivers() {
        static driver_registry value;

        return value;
    }

    bool register_device_event_listener(device_event_listener listener) {
        if (listener == nullptr)
            return false;

        for (device_event_listener entry : device_listeners) {
            if (entry == listener)
                return false;
        }

        for (device_event_listener& entry : device_listeners) {
            if (entry != nullptr)
                continue;

            entry = listener;

            return true;
        }

        return false;
    }

    void unregister_device_event_listener(device_event_listener listener) {
        for (device_event_listener& entry : device_listeners) {
            if (entry == listener)
                entry = nullptr;
        }
    }
} // namespace astia::hw
