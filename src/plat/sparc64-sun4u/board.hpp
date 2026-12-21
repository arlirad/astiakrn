#pragma once

#include <astia/common.hpp>

// QEMU sun4u platform constants.  The firmware is OpenBIOS (IEEE 1275 Open
// Firmware), so there is no flattened device tree at handoff; these are the
// physical addresses the port maps for itself.
namespace astia::plat::sparc64_sun4u {
    // QEMU's default sun4u machine: 128 MiB of RAM at address zero.
    inline constexpr astia::u64 ram_base   = 0;
    inline constexpr astia::u64 ram_window = 0x8000000;

    // NS16550A serial console on the ebus ISA window (COM1).  The firmware
    // reaches it through the MMU-bypass ASI at this physical address.
    inline constexpr astia::u64 serial_base   = 0x1fe020003f8;
    inline constexpr astia::u64 serial_window = 0x8;

    // Sabre PCI host bridge windows taken from the OpenBIOS device tree.
    inline constexpr astia::u64 sabre_config_base     = 0x1fe00000000;
    inline constexpr astia::u64 sabre_pci_config_base = 0x1fe01000000;
    inline constexpr astia::u64 sabre_pci_io_base     = 0x1fe02000000;

    // The Sabre maps the whole PCI memory space into CPU physical space at
    // this base (QEMU sun4u PBM_MEM_BASE): a BAR address A is at CPU address
    // pci_mem_base + A.
    inline constexpr astia::u64 pci_mem_base = 0x1ff00000000;

    // OpenBIOS programs the CPU clock at 100 MHz; %tick counts CPU clocks.
    inline constexpr astia::u64 tick_hz = 100000000;

    // OpenBIOS maps the kernel at this virtual base and enters 0x4000 above
    // it.  The port links at the entry address.
    inline constexpr astia::u64 firmware_virtual_base = 0x40000000;
    inline constexpr astia::u64 kernel_virtual_base   = 0x40004000;
} // namespace astia::plat::sparc64_sun4u
