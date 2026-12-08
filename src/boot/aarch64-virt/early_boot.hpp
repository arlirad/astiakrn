#pragma once

#include <astia/boot.hpp>
#include <astia/boot/aarch64/virt.hpp>
#include <astia/common.hpp>

namespace astia::dev {
    class console_backend;
}

namespace astia::boot::aarch64::virt::early {
    /// Parse the DTB at the trusted RAM base, build and activate the identity
    /// kernel page map, register the PL011 diagnostic console, and fill the
    /// bootloader-agnostic boot info.
    bool prepare();

    /// Boot info produced by prepare(); valid for the life of the kernel.
    const astia::boot::boot_info& info();

    /// AArch64 platform details (GIC/PCI/virtio windows) parsed from the DTB.
    const astia::boot::aarch64::virt::boot_info& platform_info();

    /// The PL011 console backend registered by prepare().
    astia::dev::console_backend* serial_console_backend();
} // namespace astia::boot::aarch64::virt::early
