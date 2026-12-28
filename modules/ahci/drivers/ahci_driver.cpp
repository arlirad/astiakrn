#include <astia/core/name.hpp>
#include <astia/core/task.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/di/context.hpp>
#include <astia/error.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/share.hpp>
#include <astia/module.hpp>

#include "../ahci.hpp"

namespace {
    using ahci_logs = astia::log::context<"ahci">;

    class ahci_driver final : public astia::hw::driver {
        public:
        const char* name() const override {
            return "ahci";
        }

        bool match(const astia::hw::device_info& info) const override {
            const auto* pci = astia::hw::pci_device_info::get(info);
            return pci != nullptr && astia::ahci::pci_match(&pci->device());
        }

        astia::core::task<astia::i64> probe(const astia::hw::device_info& info) override {
            const auto* pci_info = astia::hw::pci_device_info::get(info);
            if (pci_info == nullptr)
                co_return -ENODEV;

            auto* pci = astia::di::current().resolve<astia::hw::pci_registry>()->find(
                pci_info->device().bdf);
            if (pci == nullptr)
                co_return -ENODEV;

            auto controller = astia::mm::share<ahci_controller>();
            if (!controller || !controller->probe(*pci)) {
                co_return -ENODEV;
            }

            auto block = astia::mm::share<ahci_block>(controller, controller->sectors(),
                                                      controller->sector_size());
            if (!block) {
                (void) controller->detach();

                co_return -ENOMEM;
            }

            astia::mm::shptr<astia::dev::device> device = block;
            auto file = astia::dev::make_device_file(device, owner());
            if (!file) {
                (void) controller->detach();

                co_return -ENOMEM;
            }

            char path[32]{};
            if (!astia::core::name::name_number_increment(path, sizeof path,
                                                          "/dev/ahci%")) {
                (void) controller->detach();

                co_return -ENOMEM;
            }

            astia::fs::device_node_descriptor node{};
            node.name        = path + 5;
            node.node        = file;
            node.type        = astia::fs::file_type::block;
            node.permissions = astia::fs::default_block_device_permissions;

            astia::fs::device_node_handle handle{};
            if (astia::fs::register_device_node(node, handle) < 0) {
                (void) controller->detach();

                co_return -ENODEV;
            }

            controller->set_product(device);
            controller->set_file(file);
            controller->set_node(handle);
            controller->set_path(path);
            pci_info->set_driver_data(controller.get());

            ahci_logs::info("%s=%u", "port", controller->port());
            ahci_logs::info("%s=%s", "serial", controller->serial());
            ahci_logs::info("%s=%llu", "sectors",
                            static_cast<unsigned long long>(controller->sectors()));
            ahci_logs::info(
                "%s=%llu", "capacity_bytes",
                static_cast<unsigned long long>(controller->capacity_bytes()));

            co_return 0;
        }

        astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
            co_return 0;
        }

        astia::core::task<void> stop(const astia::hw::device_info&) override {
            co_return astia::error_t::enone;
        }

        astia::hw::product_handle publish(const astia::hw::device_info& info) override {
            const auto* pci  = astia::hw::pci_device_info::get(info);
            auto* controller = pci == nullptr || !astia::ahci::pci_match(&pci->device())
                                   ? nullptr
                                   : static_cast<ahci_controller*>(pci->driver_data());
            if (controller == nullptr)
                return {};

            astia::hw::product_handle product = controller->product();
            return product;
        }

        astia::core::task<void> remove(const astia::hw::device_info& info) override {
            const auto* pci = astia::hw::pci_device_info::get(info);
            if (pci == nullptr)
                co_return astia::error_t::enodev;

            if (!astia::ahci::pci_match(&pci->device()))
                co_return astia::error_t::enodev;

            auto* controller = static_cast<ahci_controller*>(pci->driver_data());
            if (controller == nullptr)
                co_return astia::error_t::enodev;

            auto keep_alive = controller->product();

            if (!controller->detach())
                co_return astia::error_t::ebusy;

            (void) astia::fs::unregister_device_node(controller->node());
            controller->clear_node();
            pci->set_driver_data(nullptr);
            controller->set_file({});
            controller->set_product({});
            keep_alive = {};
            co_return astia::error_t::enone;
        }

        astia::core::task<bool> selftest() override {
            for (astia::u32 index = 0;
                 index < astia::di::current().resolve<astia::hw::pci_registry>()->count();
                 ++index) {
                const auto* info =
                    astia::di::current().resolve<astia::hw::pci_registry>()->at_info(
                        index);
                const auto* pci =
                    info == nullptr ? nullptr : astia::hw::pci_device_info::get(*info);
                auto* controller =
                    pci == nullptr || !astia::ahci::pci_match(&pci->device())
                        ? nullptr
                        : static_cast<ahci_controller*>(pci->driver_data());
                if (controller != nullptr) {
                    if (!controller->selftest())
                        co_return false;

                    astia::u8 registered[512]{};
                    auto      result = co_await astia::module::read_registered(
                        controller->path(), registered, sizeof registered, 0);

                    if (!result || result.value != 0)
                        co_return false;

                    static constexpr char marker[] = "ASTIA_AHCI_READ";

                    for (astia::u32 offset = 0; offset < sizeof marker - 1; ++offset) {
                        if (registered[offset] != static_cast<astia::u8>(marker[offset]))
                            co_return false;
                    }

                    ahci_logs::info("%s", "read selftest ok");

                    co_return true;
                }
            }

            co_return false;
        }
    };

    ahci_driver driver;
} // namespace

astia::core::task<void> module_main() {
    astia::hw::driver_handle handle{};

    co_return astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
        driver, handle, astia::hw::kernel_owner,
        astia::hw::driver_resource_mmio | astia::hw::driver_resource_dma |
            astia::hw::driver_resource_device_file) == 0
        ? astia::error_t::enone
        : astia::error_t::eio;
}
