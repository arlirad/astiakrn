#include "support/test.hpp"

#include <cstddef>

#define private public
#define protected public
#include <astia/dev/pci_irq.hpp>
#include <astia/hw/pci.hpp>
#undef protected
#undef private

ASTIA_TEST(module_abi_layout_pins_published_pci_offsets) {
#if defined(__x86_64__)
    ASTIA_CHECK(sizeof(astia::hw::pci_device) == 704);
    ASTIA_CHECK(__builtin_offsetof(astia::hw::pci_device, interrupt) == 672);
    ASTIA_CHECK(__builtin_offsetof(astia::hw::pci_device, interrupt_blocker) == 696);
    ASTIA_CHECK(__builtin_offsetof(astia::hw::pci_device_info, value_) == 312);
    ASTIA_CHECK(__builtin_offsetof(astia::hw::pci_device_info, _driver_data) == 1016);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _device_ref) == 16);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _device) == 24);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _route) == 32);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _callback) == 64);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _polled) == 88);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _listeners) == 112);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _line) == 148);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _active) == 161);
#endif
}
