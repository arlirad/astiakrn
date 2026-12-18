#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/heap.hpp>

#include "../../arch/armv7/mmu.hpp"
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

        astia::arch::cpu::interrupts();

        co_return astia::error_t::enone;
    }

    /// Expose the PL011 as the process console tty: registers `/dev/console`
    /// backed by the serial backend so standard streams can be opened.
    astia::core::task<void> step_console(astia::init::context&) {
        if (!astia::dev::serial_console_init(
                astia::boot::armv7::virt::serial_console_backend()))
            co_return astia::error_t::eio;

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
