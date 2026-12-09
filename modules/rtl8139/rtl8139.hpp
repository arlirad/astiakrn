#pragma once

#include <astia/hw/pci.hpp>
#include <astia/net/netdev.hpp>

namespace astia::rtl8139 {
    /// Controller entry points used by the driver glue in drivers/.
    /// The controller itself stays private to rtl8139.cpp.
    int  probe(const astia::hw::pci_device_info& info);
    int  detach(const astia::hw::pci_device_info& info);
    void release(const astia::hw::pci_device_info& info);
    int  selftest();

    astia::net::netdev* netdev(const astia::hw::pci_device_info& info);
} // namespace astia::rtl8139
