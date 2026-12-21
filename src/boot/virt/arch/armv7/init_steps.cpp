#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/heap.hpp>

#include "../../arch/armv7/gicv2.hpp"
#include "../../arch/armv7/local_interrupts.hpp"
#include "../../arch/armv7/mmu.hpp"
#include "../../arch/armv7/pci_config.hpp"
#include "../../arch/armv7/pci_intx.hpp"
#include "../../dev/console.hpp"
#include "generic_boot.hpp"
#include "smp.hpp"

// Platform steps of the generic init graph on ARMv7 `virt`: publish the boot
// handoff and install the kernel page map the heap is backed from.
namespace astia::boot::armv7::virt::early {
    namespace {
        /// Heap window: above the identity-mapped range, so its 4 KiB pages
        /// get fresh level-2 tables instead of splitting mapped sections.
        constexpr astia::u64 heap_base = 0x80000000ull;

        /// Heap backing pages are kernel allocations: writable, never
        /// executed, mapped through the kernel page map.
        bool heap_map(astia::u64 virt, astia::u64 phys) {
            return astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable);
        }
    } // namespace

    astia::core::task<void> step_boot(astia::init::context& ctx) {
        ctx.info = &astia::boot::armv7::virt::generic_info();

        const auto& platform = astia::boot::armv7::virt::platform_info();

        if (platform.pci_present) {
            astia::arch::armv7::set_pci_ecam(
                platform.pci_ecam.base, platform.pci_ecam.size, platform.pci_bus_start,
                platform.pci_bus_end);
            astia::arch::armv7::set_pci_mmio_window(platform.pci_mmio.base,
                                                    platform.pci_mmio.size);

            astia::hw::pci_bar_window window{};

            window.base     = platform.pci_mmio.base;
            window.limit    = platform.pci_mmio.base + platform.pci_mmio.size;
            window.is_64bit = false;

            (void) astia::hw::pci_add_bar_window(window);
            (void) astia::hw::pci_set_bar_validator(
                astia::arch::armv7::pci_bar_window_valid);

            const bool mapped = astia::hw::pci_set_mmio_mapper(
                astia::arch::pci_mmio_map, astia::arch::pci_mmio_unmap);

            astia::log::context<"boot">::child<"pci">::info(
                "ecam=%llx size=%llx bus=%u..%u mmio=%llx+%llx mapper=%d",
                static_cast<unsigned long long>(platform.pci_ecam.base),
                static_cast<unsigned long long>(platform.pci_ecam.size),
                platform.pci_bus_start, platform.pci_bus_end,
                static_cast<unsigned long long>(platform.pci_mmio.base),
                static_cast<unsigned long long>(platform.pci_mmio.size), mapped);
        }

        co_return astia::error_t::enone;
    }

    /// Adopt the early identity map into the kernel page map, activate it and
    /// publish the heap window.  From here on every generic mapping (heap,
    /// address spaces) goes through page_map.
    astia::core::task<void> step_paging(astia::init::context&) {
        astia::arch::page_map map = astia::arch::page_map::create();

        if (!map.valid())
            co_return astia::error_t::enomem;

        auto* root = reinterpret_cast<astia::u32*>(static_cast<astia::usz>(map.root()));
        const astia::u32* identity = astia::arch::armv7::mmu::identity_root();

        // Adopt the early identity map, but drop user access from the kernel
        // window: it is shared into every process root, so the device and RAM
        // sections must stay privileged-only.  (The bring-up stage keeps its
        // own table, where the user-mode proof runs from identity RAM.)
        constexpr astia::usz kernel_window_slot =
            static_cast<astia::usz>(
                astia::arch::user_layout_policy::kernel_window_base) >>
            20;

        for (astia::usz slot = 0; slot < 4096; ++slot) {
            astia::u32 entry = identity[slot];

            if (slot >= kernel_window_slot && (entry & 0x3u) == 0x2u) {
                // Section: AP[1:0]=01, AP[2]=0 -> privileged RW, user none.
                entry = (entry & ~(0x3u << 10)) | (0x1u << 10);
            }

            root[slot] = entry;
        }

        *astia::arch::kernel_page_map() = static_cast<astia::arch::page_map&&>(map);

        astia::arch::kernel_page_map()->activate();

        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base),
                                   astia::mm::heap::region_bytes, heap_map,
                                   astia::mm::heap::unmap_kernel_page);

        co_return astia::error_t::enone;
    }

    /// Arm the timer PPI in the GIC and open the IRQ gate: from here the
    /// generic tick reaches the scheduler hook.
    astia::core::task<void> step_interrupts(astia::init::context&) {
        if (!astia::arch::init_interrupts())
            co_return astia::error_t::eio;

        // Publish the host bridge INTx routes now that the GIC is up and the
        // boot CPU's target is known; a PCI driver later claims its pin
        // through pci_irq without ACPI.
        const auto& platform = astia::boot::armv7::virt::platform_info();

        const astia::u32 target = astia::arch::armv7::smp::gic_target(0);

        if (platform.pci_present && target != 0)
            astia::arch::armv7::install_pci_intx(platform.pci_intx,
                                                 static_cast<astia::u8>(target));

        astia::arch::cpu::interrupts();

        co_return astia::error_t::enone;
    }

    /// Expose the PL011 as the process console tty: registers `/dev/console`
    /// backed by the serial backend so standard streams can be opened, then
    /// routes its receive interrupt into the tty input path.
    astia::core::task<void> step_console(astia::init::context&) {
        if (!astia::dev::serial_console_init(
                astia::boot::armv7::virt::serial_console_backend()))
            co_return astia::error_t::eio;

        const auto& platform = astia::boot::armv7::virt::platform_info();

        using logs = astia::log::context<"boot">::child<"console">;

        // The INTID is the interrupt's identity everywhere on the port.  The
        // generic IRQ layer's line table is u8-wide, so a line is the low
        // eight bits of that INTID - the same namespace the timer PPI, the
        // reschedule SGI and the PCI INTx bridge use.  The GIC programming
        // below keeps the full u32 INTID.
        const astia::u32 intid = platform.console_irq;

        // No routable interrupt specifier (none, a foreign interrupt
        // parent, a PPI, or an INTID the u8 table cannot name): leave the
        // console write-only rather than guess a GIC line, and say so
        // instead of failing the boot.
        if (intid == 0 || intid > 0xff) {
            logs::warning("intid=%u is not routable through the u8 line table; "
                          "console stays write-only",
                          intid);

            co_return astia::error_t::enone;
        }

        const astia::u8 line = static_cast<astia::u8>(intid);

        if (!astia::arch::register_irq_handler(
                line, astia::boot::armv7::virt::serial_console_irq)) {
            logs::warning("line=%u is already claimed; console stays write-only",
                          static_cast<unsigned>(line));

            co_return astia::error_t::enone;
        }

        const astia::u32 target = astia::arch::armv7::smp::gic_target(0);
        if (target == 0) {
            logs::warning("no GIC target for line=%u; console stays write-only",
                          static_cast<unsigned>(line));

            co_return astia::error_t::enone;
        }

        // Shared SPI configuration, as for PCI INTx: Group 1 when the GIC
        // has Security extensions, boot-CPU target, level trigger (the
        // PL011 receive line is level-high).  Pending is dropped before the
        // enable so a byte already in the FIFO is delivered once, not as a
        // stale edge.
        astia::arch::armv7::gicv2::set_group(
            intid, astia::arch::armv7::gicv2::security_extensions());
        astia::arch::armv7::gicv2::set_priority(intid, 0xa0);
        astia::arch::armv7::gicv2::set_target(intid, static_cast<astia::u8>(target));
        astia::arch::armv7::gicv2::set_config(intid, false);
        astia::arch::armv7::gicv2::clear_pending(intid);
        astia::arch::armv7::gicv2::enable_interrupt(intid);

        if (!astia::boot::armv7::virt::serial_console_enable_receive())
            logs::warning("PL011 receive could not be enabled on line=%u; "
                          "console stays write-only",
                          static_cast<unsigned>(line));

        co_return astia::error_t::enone;
    }

    /// Bring up every secondary CPU the FDT describes through PSCI, then
    /// report the resulting topology.  The secondaries park until the
    /// scheduler publishes their per-CPU state in the scheduler_arch step.
    astia::core::task<void> step_smp(astia::init::context&) {
        const astia::boot::armv7::virt::boot_info& platform =
            astia::boot::armv7::virt::platform_info();

        astia::u32 online = 1;

        if (!astia::boot::armv7::virt::smp::start(platform, online))
            co_return astia::error_t::eio;

        astia::log::info("smp: online=%u requested=%u", online, platform.cpu_count);

        co_return astia::error_t::enone;
    }
} // namespace astia::boot::armv7::virt::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::armv7::virt::early::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::armv7::virt::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::armv7::virt::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::armv7::virt::early::step_console, "fs",
                "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::armv7::virt::early::step_smp, "boot_info",
                "interrupts")
