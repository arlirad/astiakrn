// Driver glue for the RTL8139 controller: matches the PCI function, hands it
// the shared interrupt handle and publishes the netdev.  The controller class
// lives in rtl8139.hpp, so this file owns its instances directly.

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

    rtl8139* controller_of(const astia::hw::pci_device_info& info) {
        return static_cast<rtl8139*>(info.driver_data());
    }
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

#if !defined(__powerpc64__)
        if (irq == nullptr)
            co_return -ENODEV;
#endif

        auto* controller = new rtl8139;

        if (controller == nullptr)
            co_return -ENOMEM;

#if defined(__powerpc64__)
        // Bring-up: the pseries port cannot deliver INTx yet, so the
        // controller runs in probed_no_irq and the idle/syscall path polls
        // it.  Remove when XICS interrupt delivery lands.
        if (irq != nullptr)
            controller->use(*irq);
#else
        controller->use(*irq);
#endif

        if (controller->probe(stable) != 0) {
            delete controller;

            co_return -ENODEV;
        }

        pci->set_driver_data(controller);

        astia::net::netdev* device = controller->device();

        const auto generated =
            astia::core::name::get_network<astia::core::name::network::ethernet>();

        if (!generated) {
            if (controller->detach_process() == 0) {
                pci->set_driver_data(nullptr);

                delete controller;
            }

            co_return -ENOMEM;
        }

        device->set_name(generated.c_str());

        if (!astia::net::devices().register_device(*device)) {
            if (controller->detach_process() == 0) {
                pci->set_driver_data(nullptr);

                delete controller;
            }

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

        rtl8139* controller = controller_of(*pci);

        if (controller == nullptr)
            co_return astia::error_t::enodev;

        astia::net::netdev* device = controller->device();

        if (controller->detach_process() != 0) {
            rtl8139_logs::info("detach deferred: irq dispatch in flight");

            co_return astia::error_t::ebusy;
        }

        (void) co_await astia::net::bus::unbind(*device);
        astia::net::devices().unregister_device(*device);
        pci->set_driver_data(nullptr);

        delete controller;

        co_return astia::error_t::enone;
    }

    astia::core::task<bool> selftest() override {
        for (astia::u32 index = 0; index < astia::hw::pci_devices().count(); ++index) {
            const auto* info       = astia::hw::pci_devices().at_info(index);
            rtl8139*    controller = info == nullptr ? nullptr : controller_of(*info);

            if (controller != nullptr)
                co_return controller->selftest() != 0;
        }

        co_return false;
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
