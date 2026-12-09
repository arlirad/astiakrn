// Driver glue for the RTL8139 controller: matches the PCI function, hands it
// the shared interrupt handle and publishes the netdev.  The controller and
// its IRQ plumbing live in rtl8139.cpp.

#include <astia/core/name.hpp>
#include <astia/core/task.hpp>
#include <astia/dev/pci_irq.hpp>
#include <astia/error.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/net/bus.hpp>
#include <astia/net/registry.hpp>

#include "../rtl8139.hpp"
#include "../rtl8139_protocol.hpp"

namespace {
    using rtl8139_logs = astia::log::context<"rtl8139">;
} // namespace

class rtl8139_driver final : public astia::hw::driver {
    public:
    const char* name() const override {
        return "rtl8139";
    }

    bool match(const astia::hw::device_info& info) const override {
        const auto* pci = astia::hw::pci_device_info::get(info);

        return pci != nullptr && astia::rtl8139::pci_match(&pci->device());
    }

    astia::core::task<astia::i64> probe(const astia::hw::device_info& info) override {
        const auto* pci = astia::hw::pci_device_info::get(info);

        if (pci == nullptr)
            co_return -ENODEV;

        auto* stable = astia::hw::pci_devices().find(pci->device().bdf);

        if (stable == nullptr)
            co_return -ENODEV;

        astia::dev::irq* irq = astia::dev::pci_irq_for(*stable);

        if (irq == nullptr)
            co_return -ENODEV;

        pci->attach_irq(irq);

        if (astia::rtl8139::probe(*pci) != 0)
            co_return -ENODEV;

        astia::net::netdev* device = astia::rtl8139::netdev(*pci);

        if (device == nullptr) {
            astia::rtl8139::release(*pci);

            co_return -ENODEV;
        }

        const auto generated =
            astia::core::name::get_network<astia::core::name::network::ethernet>();

        if (!generated) {
            if (astia::rtl8139::detach(*pci) == 0)
                astia::rtl8139::release(*pci);

            co_return -ENOMEM;
        }

        device->set_name(generated.c_str());

        if (!astia::net::devices().register_device(*device)) {
            if (astia::rtl8139::detach(*pci) == 0)
                astia::rtl8139::release(*pci);

            co_return -ENODEV;
        }

        (void) co_await astia::net::bus::bind(*device);

        co_return 0;
    }

    astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
        co_return 0;
    }

    astia::core::task<void> stop(const astia::hw::device_info&) override {
        co_return astia::error_t::enone;
    }

    astia::hw::product_handle publish(const astia::hw::device_info&) override {
        return {};
    }

    astia::core::task<void> remove(const astia::hw::device_info& info) override {
        const auto* pci = astia::hw::pci_device_info::get(info);

        if (pci == nullptr)
            co_return astia::error_t::enodev;

        astia::net::netdev* device = astia::rtl8139::netdev(*pci);

        if (device == nullptr)
            co_return astia::error_t::enodev;

        if (astia::rtl8139::detach(*pci) != 0) {
            rtl8139_logs::info("detach deferred: irq dispatch in flight");

            co_return astia::error_t::ebusy;
        }

        (void) co_await astia::net::bus::unbind(*device);
        astia::net::devices().unregister_device(*device);
        astia::rtl8139::release(*pci);
        co_return astia::error_t::enone;
    }

    astia::core::task<bool> selftest() override {
        co_return astia::rtl8139::selftest() != 0;
    }
};

rtl8139_driver driver;

astia::core::task<void> module_main() {
    astia::hw::driver_handle handle{};

    co_return astia::hw::drivers().register_driver(
        driver, handle, astia::hw::kernel_owner,
        astia::hw::driver_resource_mmio | astia::hw::driver_resource_dma |
            astia::hw::driver_resource_msix | astia::hw::driver_resource_async) == 0
        ? astia::error_t::enone
        : astia::error_t::eio;
}
