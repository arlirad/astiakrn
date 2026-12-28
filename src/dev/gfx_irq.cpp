#include <astia/api/errno.h>
#include <astia/dev/pci_irq.hpp>
#include <astia/gfx/device.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>

// Bridge the display's PCI interrupt to gfx.  gfx cannot depend on dev, so
// the listener lives here and calls the device's interrupt entry point; the
// display-side handler retires the vblank and wakes its service task.

namespace astia::dev {
    namespace {
        class vblank_listener final : public irqable {
            public:
            explicit vblank_listener(gfx::device& hardware) : _hardware(hardware) {}

            void irq() override {
                _hardware.notify_vblank();
            }

            private:
            gfx::device& _hardware;
        };

        core::task<void> step_gfx_irq(init::context& ctx) {
            gfx::device* hardware = gfx::primary();
            if (hardware == nullptr)
                co_return error_t::enone;

            hw::pci_registry& registry = *ctx.resolve<hw::pci_registry>();

            for (u32 index = 0; index < hw::pci_registry::max_devices; ++index) {
                hw::pci_device* device = registry.at(index);

                if (device == nullptr || device->vendor_id != 0x8086 ||
                    device->class_code != 0x03)
                    continue;

                irq* source = pci_irq_for(*device);
                if (source == nullptr)
                    continue;

                static vblank_listener listener(*hardware);

                listener.use(*source);

                if (!listener.claim() || !listener.unmask()) {
                    (void) listener.release();

                    co_return error_t::eio;
                }

                co_return error_t::enone;
            }

            co_return error_t::enone;
        }
    } // namespace
} // namespace astia::dev

ASTIA_INIT_STEP(devices, gfx_irq, astia::dev::step_gfx_irq, "fs", "gfx_node")
