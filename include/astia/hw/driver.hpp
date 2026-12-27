#pragma once

#include <astia/common.hpp>
#include <astia/core/context.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/di/inject.hpp>
#include <astia/error.hpp>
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

    /// Resource classes a driver may claim through the registry.  A
    /// registration declares the classes its driver can acquire; every
    /// tracked resource is tagged with one class so teardown can order them.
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

    class driver_registry;

    /// Release hook for one tracked resource.  The registry runs it exactly
    /// once: when the driver releases the handle, or during binding teardown
    /// after remove() returned.  It must not block, await, take the registry
    /// lock, or touch the coroutine frame of probe()/start()/stop()/remove():
    /// a destroyed bind task can run it after that frame is gone.  `context`
    /// must outlive the binding, so point it at driver-owned state, not at a
    /// local of the lifecycle coroutine.
    struct resource_release {
        void (*release)(void* context) = nullptr;
        void* context                  = nullptr;
    };

    /// Token for one tracked resource of a binding.  It carries the binding
    /// slot, the ledger index and the entry generation, so a handle left over
    /// from an already released resource never aliases a later one.
    struct resource_handle {
        u32 binding    = 0;
        u32 index      = 0;
        u32 generation = 0;

        constexpr bool valid() const {
            return binding != 0;
        }

        friend constexpr bool operator==(resource_handle, resource_handle) = default;
    };

    /// Acquisition view handed to one driver lifecycle call.  It stays valid
    /// only for the duration of that call.  Resources acquired through it are
    /// owned by the binding: the registry rolls them back when the lifecycle
    /// step fails and releases whatever the driver left behind after remove()
    /// returned.  A driver may also release a handle early, for example in
    /// remove() once the hardware is quiesced.
    class resource_scope {
        public:
        resource_scope()                                 = default;
        resource_scope(const resource_scope&)            = delete;
        resource_scope& operator=(const resource_scope&) = delete;

        /// Track `release` as a resource of `kind`.  Fails with -EINVAL for a
        /// null hook or an unknown class, -EPERM when the registration did not
        /// declare the class, -ENOENT when the binding is already tearing
        /// down, and -ENOSPC when the ledger is full.
        optional<resource_handle> acquire(driver_resource kind, resource_release release);

        /// Release one tracked resource early.  Returns false for a stale,
        /// foreign or already released handle.
        bool release(resource_handle handle);

        /// Whether `handle` is still tracked by this scope's binding.
        bool owns(resource_handle handle) const;

        /// Number of resources currently tracked by this scope's binding.
        u32 count() const;

        private:
        friend class driver_registry;

        resource_scope(driver_registry& registry, device_handle binding)
            : _registry(&registry), _binding(binding) {}

        driver_registry* _registry = nullptr;
        device_handle    _binding{};
    };

    /// Device driver.  match is a cheap synchronous predicate.  The lifecycle
    /// methods are task-shaped: probe and start may await hardware readiness,
    /// stop and remove may await quiescence.
    ///
    /// The registry always calls the resource_scope overloads.  The scope
    /// overloads default to forwarding to the legacy methods, so an existing
    /// driver keeps working unchanged; a driver migrating its resource
    /// ownership overrides the scope overloads instead and acquires IRQ,
    /// MSI-X, MMIO, DMA, device-file and async resources through the scope.
    ///
    /// Rollback: on probe() failure the registry releases every resource the
    /// driver acquired through the scope, because it tries the next candidate
    /// without calling remove(); anything else the driver acquired is its own
    /// to release.  A failed start() is rolled back by the registry with
    /// stop() followed by remove(), and then the same tracked-resource
    /// rollback.  After a successful remove() the registry releases whatever
    /// the driver did not release itself.
    ///
    /// Boot-time PCI binding cannot suspend yet (no scheduler), so the
    /// registry's `*_sync` adapters reject a lifecycle method that needs a
    /// real suspension with -EWOULDBLOCK.
    class driver {
        public:
        driver() = default;

        /// Context-aware construction for drivers that use `di::inject`.
        explicit driver(core::context& context) : _context(&context) {}

        virtual ~driver() = default;

        virtual const char* name() const                           = 0;
        virtual bool        match(const device_info& device) const = 0;

        /// Legacy lifecycle entry points.  They remain virtual so existing
        /// drivers keep compiling and running; the registry reaches them
        /// through the scope overloads below.  The defaults are ordinary
        /// (non-coroutine) functions on purpose: a coroutine body in this
        /// header would make every including translation unit depend on the
        /// task runtime.
        virtual core::task<i64> probe(const device_info&) {
            return core::task<i64>(error_t::enosys);
        }

        virtual core::task<i64> start(const device_info&) {
            return core::task<i64>(error_t::enosys);
        }

        virtual core::task<void> stop(const device_info&) {
            return core::task<void>(error_t::enone);
        }

        virtual core::task<void> remove(const device_info&) {
            return core::task<void>(error_t::enone);
        }

        /// Scope-aware entry points, called by the registry.  The forwarding
        /// bodies are deliberately not coroutines: a driver that has not
        /// migrated keeps running through the legacy methods without pulling
        /// the task runtime into every unit that includes this header.
        virtual core::task<i64> probe(const device_info& device, resource_scope&) {
            return probe(device);
        }

        virtual core::task<i64> start(const device_info& device, resource_scope&) {
            return start(device);
        }

        virtual core::task<void> stop(const device_info& device, resource_scope&) {
            return stop(device);
        }

        virtual core::task<void> remove(const device_info& device, resource_scope&) {
            return remove(device);
        }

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

        void bind_context(core::context& context) {
            _context = &context;
        }

        core::context* context() const {
            return _context;
        }

        private:
        friend class driver_registry;

        owner_id       _owner{};
        core::context* _context = nullptr;
    };

    class driver_registry {
        public:
        static constexpr u32 max_drivers = resource_limits::policy::registered_drivers;
        static constexpr u32 max_devices = resource_limits::policy::bound_devices;
        static constexpr u32 max_resources_per_binding =
            resource_limits::policy::resources_per_binding;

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

        /// Acquire a tracked resource for `binding` (claiming or bound).
        /// The registration must have declared the resource class.  The
        /// handle is released exactly once, either by release_resource() or
        /// by the registry during teardown.
        optional<resource_handle> acquire_resource(device_handle    binding,
                                                   driver_resource  kind,
                                                   resource_release release);

        /// Release one tracked resource early.  Returns false for a stale,
        /// foreign or already released handle.
        bool release_resource(resource_handle handle);

        /// Number of resources currently tracked for `binding`.
        u32 resources_held(device_handle value) const;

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

        void bind_context(core::context& context) {
            _context = &context;
        }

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

        /// One tracked resource of a binding.  `order` is the acquisition
        /// sequence used to release same-class resources newest first;
        /// `generation` invalidates handles left over from an earlier use of
        /// the slot.
        struct resource_entry {
            resource_release release{};
            driver_resource  kind       = driver_resource_irq;
            u32              order      = 0;
            u32              generation = 0;
            bool             used       = false;
        };

        struct binding {
            driver_handle          driver{};
            device_handle          handle{};
            mm::shptr<device_info> device;
            product_handle         product;
            owner_id               owner{};
            binding_state          state = binding_state::free;
            resource_entry         resources[max_resources_per_binding]{};
            u32                    resource_count         = 0;
            u32                    next_resource_order    = 0;
            bool                   resources_tearing_down = false;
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

            /// The reserved binding, or an invalid handle once committed.
            device_handle handle() const {
                return _item != nullptr ? _item->handle : device_handle{};
            }

            /// The reserved binding, for the registry's own rollback.
            binding* item() const {
                return _item;
            }

            private:
            driver_registry* _registry = nullptr;
            binding*         _item     = nullptr;
        };

        friend class resource_scope;

        static u32 resource_teardown_rank(driver_resource kind);

        /// Copy every tracked resource out of `value`, clear the ledger and
        /// run the release hooks after dropping the registry lock.  Ordered
        /// by class (device file, async, IRQ, MSI-X, DMA, MMIO) and newest
        /// first within a class.  Rejects re-acquisition while the hooks run.
        void release_resources(binding& value);

        bool resource_valid(resource_handle handle) const;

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
        core::context*          _context      = nullptr;
    };

    driver_registry& drivers();
} // namespace astia::hw
