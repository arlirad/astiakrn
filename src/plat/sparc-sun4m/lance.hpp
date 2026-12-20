#pragma once

#include <astia/common.hpp>
#include <astia/core/task.hpp>

namespace astia::net {
    class netdev;
}

// AMD Lance (Am7990 compatible) Ethernet controller behind the SS-5 LEDMA
// SBus DMA controller.  The Lance has no MAC PROM here; the driver programs
// a stable locally administered address into the initialization block.
namespace astia::plat::sparc_sun4m::lance {
    /// The device instance, nullptr until probe() succeeded.
    net::netdev* device();

    /// Map the SBus windows, program the LEDMA and IOMMU for the Lance,
    /// initialize the controller and publish the netdev.  Runs in the
    /// devices init phase (interrupts masked).
    bool probe();

    /// Poll the rings from task context (used by the boot self-test before
    /// it trusts interrupt delivery).
    void service();
    void enable_irq();

    /// Send an ARP request for the QEMU user-mode gateway through a
    /// temporary link bound by the net driver bus, wait for the reply, and
    /// report the result.  Runs in the late init phase, after interrupts are
    /// enabled.
    core::task<void> selftest();
} // namespace astia::plat::sparc_sun4m::lance
