#include <astia/acpi.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/pci_intx.hpp>
#include <astia/dev/pci_irq.hpp>
#include <astia/hw/pci.hpp>

#include "test.hpp"

namespace {
    astia::arch::irq_callback* line_callbacks = nullptr;
    astia::u32                 route_claims   = 0;
    bool                       interrupts_on  = true;
    astia::u16                 last_command   = 0;
    unsigned                   route_calls    = 0;
    unsigned                   release_calls  = 0;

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
        return line_callbacks != nullptr;
    }

    bool route_gsi(u8, u64, u8) {
        return false;
    }
} // namespace astia::arch

namespace astia::core::detail {
    bool arm_timer_callback(void*, void (*)(void*), u64) {
        return false;
    }

    bool quiesce_timer(void*) {
        return false;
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

    bool pci_msix_route::request(pci_device&, arch::interrupt_vector_handler, void*) {
        return false;
    }

    bool pci_msix_route::program() {
        return false;
    }

    bool pci_msix_route::enable() {
        return false;
    }

    bool pci_msix_route::unmask() {
        return false;
    }

    bool pci_msix_route::disable() {
        return false;
    }

    bool pci_msix_route::release() {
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
