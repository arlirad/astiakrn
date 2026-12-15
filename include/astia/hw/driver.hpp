#pragma once

#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/hw/device.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/resource_limits.hpp>

namespace astia::dev {
    class device_info;
}

namespace astia::hw {
    class product {
        public:
        virtual ~product() = default;
    };

    using product_handle = mm::shptr<product>;

    /// Resource classes a driver may claim through the registry.  The classes
    /// are recorded per registration; the concrete handles land in the staged
    /// migration.
    enum driver_resource : u32 {
        driver_resource_irq         = 1u << 0,
        driver_resource_msix        = 1u << 1,
        driver_resource_mmio        = 1u << 2,
        driver_resource_dma         = 1u << 3,
        driver_resource_device_file = 1u << 4,
        driver_resource_async       = 1u << 5,
    };

    inline constexpr u32 driver_resource_supported =
        driver_resource_irq | driver_resource_msix | driver_resource_mmio |
        driver_resource_dma | driver_resource_device_file | driver_resource_async;

    /// Identity of whatever owns a registration.  Token 0 is the kernel and
    /// its built-in devices; module loaders pass the module identity once the
    /// public module ABI exposes it.
    struct owner_id {
        u32 token = 0;

        friend constexpr bool operator==(owner_id, owner_id) = default;
    };

    inline constexpr owner_id kernel_owner{};

    /// Resolve the owner of a registration that asks for `kernel_owner`.
    /// The module loader installs this so a driver registered by a module is
    /// owned by that module rather than by the kernel; built-in drivers and
    /// every call outside a module entrypoint still resolve to the kernel.
    using owner_resolver = owner_id (*)();

    void     set_owner_resolver(owner_resolver resolver);
    owner_id current_owner();

    /// Pin the module image behind `owner` for the lifetime of a lease.
    /// `retain` returns false when the image cannot be kept mapped; the caller
    /// must not enter driver text in that case.  `release` drops the token.
    /// The kernel owner needs no pin and is always retained with a null token.
    using owner_retain  = bool (*)(owner_id owner, void** token);
    using owner_release = void (*)(void* token);

    struct owner_lifetime_hooks {
        owner_retain  retain  = nullptr;
        owner_release release = nullptr;
    };

    void set_owner_lifetime_hooks(const owner_lifetime_hooks& hooks);

    /// Pin (or release) the image behind `owner` through the installed hooks.
    /// The kernel owner retains with a null token.  Device files use this to
    /// keep a module mapped while their destructor can still run module text.
    bool retain_owner(owner_id owner, void** token);
    void release_owner(void* token);

    /// Registry handles.  Slot 0 is invalid; a handle stays valid until the
    /// matching unregister_driver()/unbind().  Do not retain one across its
    /// release: slot reuse aliases the new entry.
    struct driver_handle {
        u32 slot = 0;

        constexpr bool valid() const {
            return slot != 0;
        }

        friend constexpr bool operator==(driver_handle, driver_handle) = default;
    };

    struct device_handle {
        u32 slot = 0;

        constexpr bool valid() const {
            return slot != 0;
        }

        friend constexpr bool operator==(device_handle, device_handle) = default;
    };

    /// Device driver.  match is a cheap synchronous predicate.  The lifecycle
    /// methods are task-shaped: probe and start may await hardware readiness,
    /// stop and remove may await quiescence.
    ///
    /// probe() owns rollback: on failure it must release everything it
    /// acquired, because the registry tries the next candidate without calling
    /// remove().  A failed start() is rolled back by the registry with
    /// stop() followed by remove().
    ///
    /// Boot-time PCI binding cannot suspend yet (no scheduler), so the
    /// registry's `*_sync` adapters reject a lifecycle method that needs a
    /// real suspension with -EWOULDBLOCK.
    class driver {
        public:
        virtual ~driver() = default;

        virtual const char* name() const                           = 0;
        virtual bool        match(const device_info& device) const = 0;

        virtual core::task<i64>  probe(const device_info& device)  = 0;
        virtual core::task<i64>  start(const device_info& device)  = 0;
        virtual core::task<void> stop(const device_info& device)   = 0;
        virtual core::task<void> remove(const device_info& device) = 0;

        virtual product_handle publish(const device_info&) {
            return {};
        }

        virtual core::task<bool> selftest() {
            co_return true;
        }

        /// Owner recorded when the registry accepted the registration.  Driver
        /// callbacks run outside the module entrypoint, so image references
        /// (device files) resolve against this instead of the active module.
        owner_id owner() const {
            return _owner;
        }

        private:
        friend class driver_registry;

        owner_id _owner{};
    };

    class driver_registry {
        public:
        static constexpr u32 max_drivers = resource_limits::policy::registered_drivers;
        static constexpr u32 max_devices = resource_limits::policy::bound_devices;

        /// Register a driver.  `kernel_owner` means "the current owner": the
        /// active module for module code, the kernel otherwise.  Returns 0,
        /// -EINVAL (missing/duplicate name or invalid resource mask), -EEXIST
        /// (already registered), or -ENOSPC.
        i64 register_driver(driver& value, driver_handle& out,
                            owner_id owner     = kernel_owner,
                            u32      resources = driver_resource_supported);

        /// Release a registration.  Refused with -EBUSY while a device is
        /// bound through it or a probe/selftest lease is active.  Returns 0 or
        /// -ENOENT (unknown/released handle).
        i64 unregister_driver(driver_handle value);

        /// Number of registrations owned by `owner`.
        u32 registrations_owned_by(owner_id owner) const;

        /// Release every registration owned by `owner`, all or nothing.
        /// Refused with -EBUSY, leaving every registration in place, while any
        /// of them still has a device bound or an active probe/selftest lease.
        /// The kernel owner is rejected
        /// with -EINVAL: it has no lifetime that ends, so its registrations
        /// are never bulk-released.  Returns the number released.
        ///
        /// A module unload calls this before unmapping the image, so a raw
        /// `driver*` can never outlive the code it points into.
        i64 unregister_owner(owner_id owner);

        /// Probe every matching registration in registration order and bind
        /// the first one that starts.  The device id is claimed under `_lock`
        /// before the first suspension and stays visible as `claiming` until
        /// the probe publishes its binding or releases the claim, so a
        /// concurrent bind of the same device observes it as taken.  A failed
        /// start/remove pair leaves no binding behind.  Returns 0, -EINVAL,
        /// -EEXIST (device already claimed or bound), -ENOSPC, -ENODEV (no
        /// match), or the driver's probe/start error.
        core::task<i64> bind_device(mm::shptr<device_info> device, device_handle& out);

        /// Stop and remove one binding.  The caller that claims the binding
        /// runs the teardown; a concurrent caller is refused with -EBUSY
        /// while it is in progress.  Returns 0, -ENOENT (unknown or already
        /// released binding), -EBUSY, or the driver's remove error when the
        /// binding stays registered for a later retry.
        core::task<i64> unbind(device_handle value);

        /// Thread-context adapters for a caller that owns a kernel thread but
        /// not a coroutine (hotplug workers, boot scans).  They run the task
        /// on the current thread and may park while a driver suspends.
        i64 bind_device_sync(mm::shptr<device_info> device, device_handle& out);
        i64 unbind_sync(device_handle value);

        /// Release every binding owned by `owner` in reverse bind order.
        /// A binding another caller is already detaching is skipped.  Returns
        /// the number released, -EBUSY when a selected binding was claimed
        /// concurrently, or another negative error after the first binding
        /// whose remove was refused; that binding stays registered.
        core::task<i64> unbind_owner(owner_id owner);

        /// Release every binding in reverse bind order, skipping bindings a
        /// concurrent caller is already detaching; returns the number
        /// released, or a negative error after the first refused remove.
        core::task<i64> unbind_all();

        bool     valid(driver_handle value) const;
        bool     valid(device_handle value) const;
        owner_id owner_of(device_handle value) const;
        bool     driver_of(device_handle value, driver_handle& out) const;
        u32      devices_owned_by(owner_id owner) const;

        /// Run each registered driver's optional selftest under an image
        /// lease.  A driver whose owner cannot be pinned is not entered and
        /// makes the run fail.
        core::task<bool> selftests();

        u32 driver_count() const {
            return _driver_count;
        }

        u32 device_count() const {
            return _device_count;
        }

        /// Devices waiting for a driver.
        u32 pending_count() const;

        /// Retry every device no driver could take.  A module load calls this
        /// after its entrypoint registered new drivers, so a device that was
        /// waiting for that module binds without a second request.  Returns
        /// the number bound, or the first unexpected driver error.
        core::task<i64> rebind_pending();

        private:
        /// Binding lifecycle.  `claiming` is a device id reserved by one
        /// bind_device() before it suspends in probe/start; `detaching` is
        /// claimed by exactly one release caller so the driver teardown body
        /// runs once; a refused remove restores `bound` so a later call can
        /// retry.  A device id is `bound` or `claiming` for at most one probe
        /// at a time.
        enum class binding_state : u8 { free, claiming, bound, detaching };

        enum class release_scope { all, owner };

        struct registration {
            driver*  value = nullptr;
            owner_id owner{};
            u32      resources     = 0;
            u32      active_leases = 0;
            bool     used          = false;
        };

        /// One in-flight probe/start/selftest on a registration.  It counts as
        /// an active lease so unregistration is refused, and pins the owner's
        /// module image independently of the driver object.  Destruction
        /// releases both, including on cancellation or task destruction.
        class registration_reference {
            public:
            registration_reference()                                         = default;
            registration_reference(const registration_reference&)            = delete;
            registration_reference& operator=(const registration_reference&) = delete;

            ~registration_reference();

            /// Returns 0, -ENOENT when the registration vanished, or -EBUSY
            /// when the owner image cannot be pinned.
            i64  acquire(driver_registry& registry, driver_handle value);
            void release();

            driver* value() const {
                return _item != nullptr ? _item->value : nullptr;
            }

            owner_id owner() const {
                return _item != nullptr ? _item->owner : kernel_owner;
            }

            private:
            driver_registry* _registry = nullptr;
            registration*    _item     = nullptr;
            void*            _token    = nullptr;
        };

        struct binding {
            driver_handle          driver{};
            device_handle          handle{};
            mm::shptr<device_info> device;
            product_handle         product;
            owner_id               owner{};
            binding_state          state = binding_state::free;
        };

        /// One device id reserved across the suspending probe/start pair.
        /// `acquire` takes the duplicate check, capacity check and slot
        /// reservation under one hold of `_lock`, so two binds of the same id
        /// cannot both pass.  While held, the slot is `claiming`: it counts as
        /// registered and against capacity, and names the registration under
        /// test so unregistration is refused.  `commit` publishes the binding;
        /// destruction otherwise returns the slot to `free`, including when
        /// the bind coroutine is destroyed parked in probe() or start().
        class binding_claim {
            public:
            binding_claim()                                = default;
            binding_claim(const binding_claim&)            = delete;
            binding_claim& operator=(const binding_claim&) = delete;

            ~binding_claim();

            /// Returns 0, -EEXIST when the device is already claimed/bound,
            /// or -ENOSPC when every binding slot is taken.
            i64 acquire(driver_registry& registry, const mm::shptr<device_info>& device);

            /// Record the registration the probe is about to enter.  An
            /// unregistration between candidates must not succeed; the
            /// registration lease covers the image, this covers the binding.
            void select(driver_handle value, owner_id owner);
            void deselect();

            /// Convert the reservation into a bound device and hand out its
            /// handle.  Returns false only when the claim was already lost.
            bool commit(driver_handle value, owner_id owner, product_handle& product,
                        device_handle& out);

            void release();

            private:
            driver_registry* _registry = nullptr;
            binding*         _item     = nullptr;
        };

        u32                 take_driver_slot();
        u32                 take_device_slot();
        registration*       registration_for(driver_handle value);
        const registration* registration_for(driver_handle value) const;
        binding*            binding_for(device_handle value);
        const binding*      binding_for(device_handle value) const;
        bool                registration_is_bound_locked(driver_handle value) const;
        bool                binding_is_bound(const binding& value) const;
        bool binding_is_owned_by(const binding& value, owner_id owner) const;
        void finish_binding(binding& value, product_handle& product,
                            mm::shptr<device_info>& device);
        void restore_binding(binding& value);

        void remember_pending_locked(mm::shptr<device_info> device);
        bool forget_pending_locked(const mm::shptr<device_info>& device);
        void prune_pending_locked();

        core::task<i64> release_binding(binding& value);
        core::task<i64> release_bindings(release_scope scope,
                                         owner_id      owner = kernel_owner);

        registration            _drivers[max_drivers]{};
        binding                 _bindings[max_devices]{};
        mm::shweak<device_info> _pending[max_devices]{};
        u32                     _pending_count = 0;
        mutable core::spinlock  _lock{};
        u32                     _driver_count = 0;
        u32                     _device_count = 0; // bound + claiming
    };

    driver_registry& drivers();
} // namespace astia::hw
