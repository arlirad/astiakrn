#include <astia/acpi.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/pci_intx.hpp>
#include <astia/dev/pci_irq.hpp>
#include <astia/hw/pci.hpp>

#include "test.hpp"

#include <atomic>
#include <thread>

namespace {
    astia::arch::irq_callback* line_callbacks = nullptr;
    astia::u32                 route_claims   = 0;
    bool                       interrupts_on  = true;
    astia::u16                 last_command   = 0;
    unsigned                   route_calls    = 0;
    unsigned                   release_calls  = 0;
    bool                       unmask_result  = true;
    void (*unmask_hook)()                     = nullptr;
    std::atomic<bool> dispatch_entered{false};
    std::atomic<bool> release_dispatch{false};

    struct route_state {
        bool     msix_request_result = false;
        bool     msix_program_result = false;
        bool     msix_enable_result  = true;
        bool     msix_unmask_result  = true;
        bool     msix_disable_result = true;
        bool     msix_release_result = true;
        unsigned msix_request_calls  = 0;
        unsigned msix_program_calls  = 0;
        unsigned msix_enable_calls   = 0;
        unsigned msix_unmask_calls   = 0;
        unsigned msix_disable_calls  = 0;
        unsigned msix_release_calls  = 0;

        bool                                  msi_request_result = false;
        bool                                  msi_program_result = true;
        bool                                  msi_enable_result  = true;
        bool                                  msi_unmask_result  = true;
        bool                                  msi_disable_result = true;
        bool                                  msi_release_result = true;
        unsigned                              msi_request_calls  = 0;
        unsigned                              msi_program_calls  = 0;
        unsigned                              msi_enable_calls   = 0;
        unsigned                              msi_unmask_calls   = 0;
        unsigned                              msi_disable_calls  = 0;
        unsigned                              msi_release_calls  = 0;
        astia::arch::interrupt_vector_handler msi_handler        = nullptr;
        void*                                 msi_context        = nullptr;

        bool     arm_timer_result     = true;
        unsigned arm_timer_calls      = 0;
        unsigned quiesce_calls        = 0;
        void (*timer_callback)(void*) = nullptr;
        void* timer_context           = nullptr;
    } route{};

    bool resolve_intx(astia::u8, astia::u8, astia::u8, astia::u8, astia::u8& line,
                      astia::u32& intid, astia::u32& trigger) {
        line    = 5;
        intid   = 0x20;
        trigger = 0;

        return true;
    }

    bool route_intx(astia::u8, astia::u32, astia::u32) {
        ++route_claims;
        ++route_calls;

        return true;
    }

    bool release_intx(astia::u8, astia::u32, astia::u32& remaining) {
        ++release_calls;

        if (route_claims != 0)
            --route_claims;

        remaining = route_claims;

        return true;
    }

    void reset_fixture() {
        line_callbacks = nullptr;
        route_claims   = 0;
        interrupts_on  = true;
        last_command   = 0;
        route_calls    = 0;
        release_calls  = 0;
        unmask_result  = true;
        unmask_hook    = nullptr;

        dispatch_entered.store(false, std::memory_order_relaxed);
        release_dispatch.store(false, std::memory_order_relaxed);

        route = {};

        astia::arch::pci_intx_ops ops{};

        ops.resolve = &resolve_intx;
        ops.route   = &route_intx;
        ops.release = &release_intx;

        astia::arch::set_pci_intx_ops(ops);
    }

    void deliver_line(astia::u8 irq) {
        (void) irq;

        for (astia::arch::irq_callback* node = line_callbacks; node != nullptr;
             node                            = node->next) {
            if (node->handler != nullptr)
                node->handler(node->context);
        }
    }

    struct dispatch_listener final : astia::dev::irqable {
        using hook_type = void (*)(dispatch_listener&);

        void irq() override {
            ++calls;

            if (hook != nullptr)
                hook(*this);
        }

        unsigned  calls = 0;
        hook_type hook  = nullptr;
    };

    dispatch_listener* active_second = nullptr;
    bool               attach_result = false;
    bool               detach_result = true;
    bool               source_active = false;

    void first_callback(dispatch_listener& listener) {
        if (listener.calls != 1)
            return;

        attach_result = active_second->claim();
        detach_result = listener.source()->detach(listener);
        source_active = listener.source()->active();
    }

    void detach_self_callback(dispatch_listener& listener) {
        if (listener.calls != 1)
            return;

        detach_result = listener.source()->detach(listener);
        source_active = listener.source()->active();
    }

    void blocking_dispatch_callback(dispatch_listener&) {
        dispatch_entered.store(true, std::memory_order_release);

        while (!release_dispatch.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    }

    void reentrant_attach_failure_callback(dispatch_listener& listener) {
        if (listener.calls != 1)
            return;

        unmask_result = false;
        attach_result = active_second->claim();
        unmask_result = true;
    }
} // namespace

namespace astia::acpi {
    u64 rsdp() {
        return 0;
    }

    u64 ioapic_base() {
        return 0;
    }

    u8 gsi_for_irq(u8 irq) {
        return irq;
    }

    bool resolve_pci_route(u8, u8, u8, u8, pci_route&) {
        return false;
    }
} // namespace astia::acpi

namespace astia::arch {
    void cpu::interrupts() {
        interrupts_on = true;
    }

    void cpu::nointerrupts() {
        interrupts_on = false;
    }

    bool cpu::check_interrupts() {
        return interrupts_on;
    }

    bool register_irq_callback(u8, irq_callback& callback) {
        callback.next = nullptr;

        irq_callback** link = &line_callbacks;

        while (*link != nullptr) {
            link = &(*link)->next;
        }

        *link = &callback;

        return true;
    }

    bool unregister_irq_callback(u8, irq_callback& callback) {
        irq_callback** link = &line_callbacks;

        while (*link != nullptr) {
            if (*link == &callback) {
                *link         = callback.next;
                callback.next = nullptr;

                return true;
            }

            link = &(*link)->next;
        }

        return false;
    }

    bool mask_irq_handler(u8) {
        return line_callbacks != nullptr;
    }

    bool unmask_irq_handler(u8) {
        if (line_callbacks == nullptr)
            return false;

        if (unmask_hook != nullptr)
            unmask_hook();

        return unmask_result;
    }

    bool route_gsi(u8, u64, u8) {
        return false;
    }
} // namespace astia::arch

namespace astia::core::detail {
    bool arm_timer_callback(void* context, void (*callback)(void*), u64) {
        ++route.arm_timer_calls;

        route.timer_callback = callback;
        route.timer_context  = context;

        return route.arm_timer_result;
    }

    bool quiesce_timer(void*) {
        ++route.quiesce_calls;

        return true;
    }
} // namespace astia::core::detail

namespace astia::hw {
    u16 pci_read16(const pci_device&, u16) {
        return last_command;
    }

    bool pci_write16(const pci_device&, u16, u16 value) {
        last_command = value;

        return true;
    }

    pci_msix_route::~pci_msix_route() = default;

    pci_msix_route::pci_msix_route(pci_msix_route&& other) noexcept
        : _device(other._device), _vector(other._vector),
          _table_offset(other._table_offset), _table_index(other._table_index),
          _table_bar(other._table_bar), _mapped_by_route(other._mapped_by_route),
          _registered(other._registered), _vector_masked(other._vector_masked),
          _vector_unmasked(other._vector_unmasked),
          _disable_pending(other._disable_pending), _enabled(other._enabled) {
        other._device          = nullptr;
        other._vector          = {};
        other._table_offset    = 0;
        other._table_index     = 0;
        other._table_bar       = 0;
        other._mapped_by_route = false;
        other._registered      = false;
        other._vector_masked   = false;
        other._vector_unmasked = false;
        other._disable_pending = false;
        other._enabled         = false;
    }

    pci_msix_route& pci_msix_route::operator=(pci_msix_route&& other) noexcept {
        if (this == &other)
            return *this;

        _device          = other._device;
        _vector          = other._vector;
        _table_offset    = other._table_offset;
        _table_index     = other._table_index;
        _table_bar       = other._table_bar;
        _mapped_by_route = other._mapped_by_route;
        _registered      = other._registered;
        _vector_masked   = other._vector_masked;
        _vector_unmasked = other._vector_unmasked;
        _disable_pending = other._disable_pending;
        _enabled         = other._enabled;

        other._device          = nullptr;
        other._vector          = {};
        other._table_offset    = 0;
        other._table_index     = 0;
        other._table_bar       = 0;
        other._mapped_by_route = false;
        other._registered      = false;
        other._vector_masked   = false;
        other._vector_unmasked = false;
        other._disable_pending = false;
        other._enabled         = false;

        return *this;
    }

    bool pci_msix_route::request(pci_device& device, arch::interrupt_vector_handler,
                                 void*) {
        ++route.msix_request_calls;

        if (!route.msix_request_result)
            return false;

        _device      = &device;
        _vector      = {48, 7};
        _registered  = true;
        _table_index = 0;

        return true;
    }

    bool pci_msix_route::program() {
        ++route.msix_program_calls;

        return route.msix_program_result;
    }

    bool pci_msix_route::enable() {
        ++route.msix_enable_calls;

        return route.msix_enable_result;
    }

    bool pci_msix_route::unmask() {
        ++route.msix_unmask_calls;

        return route.msix_unmask_result;
    }

    bool pci_msix_route::disable() {
        ++route.msix_disable_calls;

        return route.msix_disable_result;
    }

    bool pci_msix_route::release() {
        if (!_registered && !_vector.valid())
            return true;

        ++route.msix_release_calls;

        if (!route.msix_release_result)
            return false;

        _device     = nullptr;
        _vector     = {};
        _registered = false;

        return true;
    }

    pci_msi_route::~pci_msi_route() = default;

    pci_msi_route::pci_msi_route(pci_msi_route&& other) noexcept
        : _device(other._device), _vector(other._vector), _capability(other._capability),
          _is_64bit(other._is_64bit), _per_vector_mask(other._per_vector_mask),
          _registered(other._registered), _programmed(other._programmed),
          _vector_masked(other._vector_masked), _vector_unmasked(other._vector_unmasked),
          _disable_pending(other._disable_pending), _enabled(other._enabled) {
        other._device          = nullptr;
        other._vector          = {};
        other._capability      = 0;
        other._is_64bit        = false;
        other._per_vector_mask = false;
        other._registered      = false;
        other._programmed      = false;
        other._vector_masked   = false;
        other._vector_unmasked = false;
        other._disable_pending = false;
        other._enabled         = false;
    }

    pci_msi_route& pci_msi_route::operator=(pci_msi_route&& other) noexcept {
        if (this == &other)
            return *this;

        _device          = other._device;
        _vector          = other._vector;
        _capability      = other._capability;
        _is_64bit        = other._is_64bit;
        _per_vector_mask = other._per_vector_mask;
        _registered      = other._registered;
        _programmed      = other._programmed;
        _vector_masked   = other._vector_masked;
        _vector_unmasked = other._vector_unmasked;
        _disable_pending = other._disable_pending;
        _enabled         = other._enabled;

        other._device          = nullptr;
        other._vector          = {};
        other._capability      = 0;
        other._is_64bit        = false;
        other._per_vector_mask = false;
        other._registered      = false;
        other._programmed      = false;
        other._vector_masked   = false;
        other._vector_unmasked = false;
        other._disable_pending = false;
        other._enabled         = false;

        return *this;
    }

    bool pci_msi_route::request(pci_device& device, const pci_interrupt_info& capability,
                                arch::interrupt_vector_handler handler, void* context) {
        (void) capability;
        ++route.msi_request_calls;

        if (!route.msi_request_result)
            return false;

        _device           = &device;
        _vector           = {48, 7};
        _registered       = true;
        _capability       = 0x50;
        _programmed       = false;
        _enabled          = false;
        route.msi_handler = handler;
        route.msi_context = context;

        return true;
    }

    bool pci_msi_route::program() {
        ++route.msi_program_calls;

        if (!route.msi_program_result)
            return false;

        _programmed = true;

        return true;
    }

    bool pci_msi_route::enable() {
        ++route.msi_enable_calls;

        if (!route.msi_enable_result)
            return false;

        _enabled = true;

        return true;
    }

    bool pci_msi_route::unmask() {
        ++route.msi_unmask_calls;

        return route.msi_unmask_result;
    }

    bool pci_msi_route::disable() {
        if (!_registered && !_vector.valid())
            return true;

        ++route.msi_disable_calls;

        return route.msi_disable_result;
    }

    bool pci_msi_route::release() {
        if (!_registered && !_vector.valid())
            return true;

        ++route.msi_release_calls;

        if (!route.msi_release_result)
            return false;

        _device          = nullptr;
        _vector          = {};
        _capability      = 0;
        _registered      = false;
        _programmed      = false;
        _enabled         = false;
        _disable_pending = false;

        return true;
    }

    bool pci_msi_request(pci_device*, arch::interrupt_vector_handler, void*,
                         pci_msi_route*) {
        return false;
    }

    bool pci_msi_program(pci_msi_route*) {
        return false;
    }

    bool pci_msi_enable(pci_msi_route*) {
        return false;
    }

    bool pci_msi_unmask(pci_msi_route*) {
        return false;
    }

    bool pci_msi_disable(pci_msi_route*) {
        return false;
    }

    bool pci_msi_release(pci_msi_route*) {
        return true;
    }

    mm::shptr<pci_device_info> pci_registry::shared_at(u32) {
        return {};
    }
} // namespace astia::hw

ASTIA_TEST(pci_irq_dispatch_allows_reentrant_attach_and_refuses_detach) {
    reset_fixture();

    astia::hw::pci_device device{};

    device.interrupt_pin  = 1;
    device.interrupt_line = 11;

    astia::dev::pci_irq source{device};
    dispatch_listener   first{};
    dispatch_listener   second{};

    first.use(source);
    second.use(source);

    first.hook    = &first_callback;
    active_second = &second;

    ASTIA_CHECK(source.attach(first));

    deliver_line(5);

    ASTIA_CHECK(first.calls == 1);
    ASTIA_CHECK(attach_result);
    ASTIA_CHECK(second.calls == 0);
    ASTIA_CHECK(!detach_result);
    ASTIA_CHECK(source_active);
    ASTIA_CHECK(second.source() == &source);

    deliver_line(5);

    ASTIA_CHECK(first.calls == 2);
    ASTIA_CHECK(second.calls == 1);

    ASTIA_CHECK(source.detach(first));
    ASTIA_CHECK(second.calls == 1);
    ASTIA_CHECK(source.detach(second));
    ASTIA_CHECK(!source.active());
    ASTIA_CHECK(route_claims == 0);
    ASTIA_CHECK(route_calls == 1);
    ASTIA_CHECK(release_calls == 1);
}

ASTIA_TEST(pci_irq_attach_dispatches_pending_level_interrupt_while_unmasking) {
    reset_fixture();

    astia::hw::pci_device device{};

    device.interrupt_pin  = 1;
    device.interrupt_line = 11;

    astia::dev::pci_irq source{device};
    dispatch_listener   listener{};

    listener.use(source);

    unmask_hook = [] { deliver_line(5); };

    ASTIA_CHECK(source.attach(listener));

    unmask_hook = nullptr;

    ASTIA_CHECK(listener.calls == 1);
    ASTIA_CHECK(source.active());
    ASTIA_CHECK(source.detach(listener));
    ASTIA_CHECK(!source.active());
    ASTIA_CHECK(route_claims == 0);
    ASTIA_CHECK(route_calls == 1);
    ASTIA_CHECK(release_calls == 1);
}

ASTIA_TEST(pci_irq_failed_attach_does_not_wait_for_other_listener_dispatch) {
    reset_fixture();

    astia::hw::pci_device device{};

    device.interrupt_pin  = 1;
    device.interrupt_line = 11;

    astia::dev::pci_irq source{device};
    dispatch_listener   first{};
    dispatch_listener   failed{};

    first.use(source);
    failed.use(source);

    first.hook = &blocking_dispatch_callback;

    ASTIA_CHECK(source.attach(first));

    std::thread dispatch([&] { deliver_line(5); });

    while (!dispatch_entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    unmask_result = false;

    const bool attached = source.attach(failed);

    unmask_result = true;

    release_dispatch.store(true, std::memory_order_release);
    dispatch.join();

    ASTIA_CHECK(!attached);
    ASTIA_CHECK(first.calls == 1);
    ASTIA_CHECK(failed.calls == 0);
    ASTIA_CHECK(source.detach(first));
    ASTIA_CHECK(!source.active());
}

ASTIA_TEST(pci_irq_reentrant_attach_failure_from_callback_does_not_deadlock) {
    reset_fixture();

    astia::hw::pci_device device{};

    device.interrupt_pin  = 1;
    device.interrupt_line = 11;

    astia::dev::pci_irq source{device};
    dispatch_listener   first{};
    dispatch_listener   second{};

    first.use(source);
    second.use(source);

    first.hook    = &reentrant_attach_failure_callback;
    active_second = &second;
    attach_result = true;

    ASTIA_CHECK(source.attach(first));
    deliver_line(5);

    ASTIA_CHECK(!attach_result);
    ASTIA_CHECK(first.calls == 1);
    ASTIA_CHECK(second.calls == 0);
    ASTIA_CHECK(source.detach(first));
    ASTIA_CHECK(!source.active());
    ASTIA_CHECK(route_claims == 0);
}

ASTIA_TEST(pci_irq_dispatch_refuses_last_listener_detach_until_drained) {
    reset_fixture();

    astia::hw::pci_device device{};

    device.interrupt_pin  = 1;
    device.interrupt_line = 11;

    astia::dev::pci_irq source{device};
    dispatch_listener   listener{};

    listener.use(source);

    listener.hook = &detach_self_callback;

    ASTIA_CHECK(source.attach(listener));

    detach_result = true;
    source_active = false;

    deliver_line(5);

    ASTIA_CHECK(listener.calls == 1);
    ASTIA_CHECK(!detach_result);
    ASTIA_CHECK(source_active);
    ASTIA_CHECK(source.active());

    deliver_line(5);

    ASTIA_CHECK(listener.calls == 2);

    ASTIA_CHECK(source.detach(listener));
    ASTIA_CHECK(!source.active());
    ASTIA_CHECK(route_claims == 0);
    ASTIA_CHECK(route_calls == 1);
    ASTIA_CHECK(release_calls == 1);

    deliver_line(5);

    ASTIA_CHECK(listener.calls == 2);
}

ASTIA_TEST(pci_irq_prefers_msi_over_legacy_and_dispatches) {
    reset_fixture();

    route.msi_request_result = true;

    astia::hw::pci_device device{};

    device.interrupt_pin          = 1;
    device.interrupt_line         = 11;
    device.interrupt.present      = true;
    device.interrupt.vector_count = 1;
    device.interrupt.capability   = 0x50;
    device.interrupt_blocker      = astia::hw::pci_interrupt_blocker::none;

    astia::dev::pci_irq source{device};
    dispatch_listener   listener{};

    listener.use(source);

    ASTIA_CHECK(source.attach(listener));
    ASTIA_CHECK(source.active());
    ASTIA_CHECK(source.message_signaled());
    ASTIA_CHECK(!source.polled());
    ASTIA_CHECK(source.line() == 0);
    ASTIA_CHECK(route.msi_request_calls == 1);
    ASTIA_CHECK(route.msi_program_calls == 1);
    ASTIA_CHECK(route.msi_enable_calls == 1);
    ASTIA_CHECK(route.msi_unmask_calls == 1);
    ASTIA_CHECK(route.msix_request_calls == 0);
    ASTIA_CHECK(route_calls == 0);

    route.msi_handler(route.msi_context);

    ASTIA_CHECK(listener.calls == 1);

    ASTIA_CHECK(source.detach(listener));
    ASTIA_CHECK(!source.active());
    ASTIA_CHECK(route.msi_disable_calls == 1);
    ASTIA_CHECK(route.msi_release_calls == 1);
}

ASTIA_TEST(pci_irq_falls_back_from_msix_to_msi) {
    reset_fixture();

    route.msix_request_result = true;
    route.msix_program_result = false;
    route.msi_request_result  = true;

    astia::hw::pci_device device{};

    device.interrupt.present      = true;
    device.interrupt.msix         = true;
    device.interrupt.vector_count = 1;
    device.interrupt.capability   = 0x60;

    astia::hw::pci_interrupt_info msi{};

    msi.present      = true;
    msi.msix         = false;
    msi.vector_count = 1;
    msi.capability   = 0x50;

    astia::dev::pci_irq source{device, &msi};

    dispatch_listener listener{};

    listener.use(source);

    ASTIA_CHECK(source.attach(listener));
    ASTIA_CHECK(source.active());
    ASTIA_CHECK(source.message_signaled());
    ASTIA_CHECK(route.msix_request_calls == 1);
    ASTIA_CHECK(route.msix_program_calls == 1);
    ASTIA_CHECK(route.msix_release_calls == 1);
    ASTIA_CHECK(route.msi_request_calls == 1);
    ASTIA_CHECK(route.msi_program_calls == 1);
    ASTIA_CHECK(route.msi_enable_calls == 1);
    ASTIA_CHECK(route.msi_unmask_calls == 1);

    ASTIA_CHECK(source.detach(listener));
    ASTIA_CHECK(route.msi_release_calls == 1);
}

ASTIA_TEST(pci_irq_blocks_fallback_when_msi_release_fails) {
    reset_fixture();

    route.msi_request_result = true;
    route.msi_program_result = false;
    route.msi_release_result = false;

    astia::hw::pci_device device{};

    device.interrupt_pin          = 1;
    device.interrupt_line         = 11;
    device.interrupt.present      = true;
    device.interrupt.vector_count = 1;
    device.interrupt.capability   = 0x50;

    astia::dev::pci_irq source{device};
    dispatch_listener   listener{};

    listener.use(source);

    ASTIA_CHECK(!source.attach(listener));
    ASTIA_CHECK(!source.active());
    ASTIA_CHECK(route.msi_request_calls == 1);
    ASTIA_CHECK(route.msi_program_calls == 1);
    ASTIA_CHECK(route.msi_release_calls == 1);
    ASTIA_CHECK(route_calls == 0);
}

ASTIA_TEST(pci_irq_unmask_failure_releases_msi) {
    reset_fixture();

    route.msi_request_result = true;
    route.msi_unmask_result  = false;

    astia::hw::pci_device device{};

    device.interrupt.present      = true;
    device.interrupt.vector_count = 1;
    device.interrupt.capability   = 0x50;

    astia::dev::pci_irq source{device};
    dispatch_listener   listener{};

    listener.use(source);

    ASTIA_CHECK(!source.attach(listener));
    ASTIA_CHECK(!source.active());
    ASTIA_CHECK(route.msi_request_calls == 1);
    ASTIA_CHECK(route.msi_release_calls == 1);
}

ASTIA_TEST(pci_irq_prefer_polled_uses_timer_source) {
    reset_fixture();

    astia::hw::pci_device device{};

    astia::dev::pci_irq source{device};
    dispatch_listener   listener{};

    source.prefer_polled(true);
    listener.use(source);

    ASTIA_CHECK(source.attach(listener));
    ASTIA_CHECK(source.active());
    ASTIA_CHECK(source.polled());
    ASTIA_CHECK(!source.message_signaled());
    ASTIA_CHECK(route.msix_request_calls == 0);
    ASTIA_CHECK(route.msi_request_calls == 0);
    ASTIA_CHECK(route.arm_timer_calls >= 1);
    ASTIA_CHECK(route.timer_callback != nullptr);

    route.timer_callback(route.timer_context);

    ASTIA_CHECK(listener.calls == 1);

    ASTIA_CHECK(source.detach(listener));
    ASTIA_CHECK(!source.active());
    ASTIA_CHECK(!source.polled());
    ASTIA_CHECK(route.quiesce_calls >= 1);
}
