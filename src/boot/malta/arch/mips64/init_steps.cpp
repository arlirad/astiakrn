#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/common.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "page_table.hpp"
#include "timer.hpp"
#include "tlb.hpp"

// Arch init steps for the generic Malta kernel.

namespace astia::boot::malta::early {
    namespace {
        // Bring-up heap in the KSEG0 direct window: physical memory is
        // reachable without a TLB entry, so an exception handler that touches
        // the heap can never take a nested TLB fault (which would ERET out of
        // the outer handler and clear EXL).  The physical range is reserved so
        // nothing else uses it; the frames the heap allocator hands out are
        // accepted and leaked on purpose.
        constexpr u64 heap_physical = 0x08000000ull;
        constexpr u64 heap_base     = 0xffffffff88000000ull;
        constexpr usz heap_bytes    = 16_mib;

        bool heap_map(u64 virtual_address, u64 physical_address) {
            // The heap lives in the direct window: the backing is already
            // addressable, so only the range matters and the frame is unused.
            (void) physical_address;

            return virtual_address >= heap_base &&
                   virtual_address < heap_base + heap_bytes;
        }
    } // namespace

    void* direct_access(u64 physical) {
        return arch::mips::direct_map(physical);
    }

    u64 direct_physical(const void* virtual_address) {
        return reinterpret_cast<u64>(virtual_address) - arch::mips::kseg0_base;
    }

    /// Resolve the loader handoff into `info` and teach the frame allocator how
    /// to reach physical memory.  On MIPS that is KSEG0, not an identity cast:
    /// physical 0 lives at 0xffffffff80000000.  This must run before the
    /// `frames` step initializes the allocator's metadata.
    core::task<void> step_boot(init::context& ctx) {
        ctx.info = static_cast<boot::boot_info*>(const_cast<void*>(ctx.start_info));

        mm::kernel_frames().configure_access(direct_access, direct_physical);

        co_return ctx.info != nullptr ? error_t::enone : error_t::eio;
    }

    /// Single CPU for now; SMP bring-up is a later milestone.
    core::task<void> step_smp(init::context&) {
        co_return error_t::enone;
    }

    /// Arm the CP0 Count/Compare tick.  The gate stays closed (kmain opens it
    /// after the early init) and device lines are enabled by their drivers.
    core::task<void> step_interrupts(init::context&) {
        constexpr u32 timer_interval = 0x00100000;

        arch::mips64::timer::rearm(timer_interval);
        arch::mips64::timer::enable_interrupt();

        co_return error_t::enone;
    }

    core::task<void> step_paging(init::context&) {
        // Keep the direct window private to the heap.
        mm::kernel_frames().reserve(heap_physical, heap_bytes);

        // Direct-mapped KSEG0 window: the mapper is a no-op, so there is
        // no unmap hook.  A failed init leaves the heap unpublished
        // and the frames leaked on purpose (the boot is fatal anyway).
        mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes, heap_map);

        co_return error_t::enone;
    }

    /// Malta's GT64120 exposes the PCI memory aperture at 0x10000000 (128 MiB,
    /// below the I/O space at 0x18000000).  The firmware leaves device BARs
    /// unprogrammed, so enumeration must be able to assign them from here or
    /// no driver can map its device.
    core::task<void> step_pci_window(init::context&) {
        hw::pci_bar_window window{};

        window.base     = 0x10000000ull;
        window.limit    = 0x18000000ull;
        window.is_64bit = false;

        (void) hw::pci_add_bar_window(window);

        // The PCI core reaches device BARs through these arch hooks; without
        // them every driver's BAR acquire is refused.
        (void) hw::pci_set_mmio_mapper(arch::pci_mmio_map, arch::pci_mmio_unmap);

        co_return error_t::enone;
    }
} // namespace astia::boot::malta::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::malta::early::step_boot)
ASTIA_INIT_STEP(devices, pci_window, astia::boot::malta::early::step_pci_window,
                "boot_info")
ASTIA_INIT_STEP(memory, paging, astia::boot::malta::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::malta::early::step_interrupts, "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::malta::early::step_smp, "boot_info",
                "interrupts")
