#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/init.hpp>
#include <astia/memory.hpp>
#include <astia/mm/heap.hpp>

#include "../../arch/armv7/mmu.hpp"
#include "../../dev/console.hpp"
#include "arch/armv7/sun4i_intc.hpp"
#include "arch/armv7/sun4i_timer.hpp"
#include "arch/armv7/sun4i_usb.hpp"
#include "board.hpp"
#include "generic_boot.hpp"

// Platform steps of the generic init graph on the Allwinner A10: publish the
// boot handoff, install the kernel page map the heap is backed from, and arm
// the A10 timer through the INTC.
namespace astia::boot::armv7::sun4i::early {
    using namespace astia::plat::sun4i;

    namespace {
        /// Heap window: above the identity-mapped DRAM, so its 4 KiB pages get
        /// fresh level-2 tables instead of splitting mapped sections.
        astia::u64 heap_window() {
            constexpr astia::u64 window_alignment = 0x200000; // 2 MiB section

            return astia::align_up(platform_info().ram_limit, window_alignment);
        }

        /// Heap backing pages are kernel allocations: writable, never
        /// executed, mapped through the kernel page map.
        bool heap_map(astia::u64 virt, astia::u64 phys) {
            return astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable);
        }

        /// Platform tick: the A10 timer is the only periodic source on the
        /// Cortex-A8, so its handler owns the PIT status bit.
        void timer_interrupt() {
            astia::plat::sun4i::timer::clear_irq();
        }
    } // namespace

    astia::core::task<void> step_boot(astia::init::context& ctx) {
        ctx.info = &generic_info();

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

        // Adopt the early identity map, but drop user access from the
        // kernel sections.  The A10 device window may start below the ARMv7
        // user-layout kernel window (sun4i overrides it to 0x01000000), so
        // sanitize from whichever is lower.
        constexpr astia::usz policy_window_slot =
            static_cast<astia::usz>(
                astia::arch::user_layout_policy::kernel_window_base) >>
            20;
        constexpr astia::usz device_window_slot = 0x01c00000u >> 20;
        constexpr astia::usz first_kernel_slot  = policy_window_slot < device_window_slot
                                                      ? policy_window_slot
                                                      : device_window_slot;

        for (astia::usz slot = 0; slot < 4096; ++slot) {
            astia::u32 entry = identity[slot];

            if (slot >= first_kernel_slot && (entry & 0x3u) == 0x2u) {
                // Section: AP[1:0]=01, AP[2]=0 -> privileged RW, user none.
                entry = (entry & ~(0x3u << 10)) | (0x1u << 10);
            }

            root[slot] = entry;
        }

        *astia::arch::kernel_page_map() = static_cast<astia::arch::page_map&&>(map);

        astia::arch::kernel_page_map()->activate();

        astia::mm::heap::configure(reinterpret_cast<void*>(heap_window()),
                                   astia::mm::heap::region_bytes, heap_map,
                                   astia::mm::heap::unmap_kernel_page);

        co_return astia::error_t::enone;
    }

    /// Arm Timer0 in the INTC and open the IRQ gate.
    astia::core::task<void> step_interrupts(astia::init::context&) {
        constexpr astia::u32 tick_hz = 100;

        constexpr astia::u32 interval = astia::plat::sun4i::timer_clock_hz / tick_hz;

        if (!astia::arch::register_irq_handler(
                static_cast<astia::u8>(astia::plat::sun4i::timer0_irq), timer_interrupt))
            co_return astia::error_t::eio;

        astia::plat::sun4i::timer::initialize(interval);
        astia::plat::sun4i::intc::enable(astia::plat::sun4i::timer0_irq);
        astia::plat::sun4i::timer::start();

        astia::arch::cpu::interrupts();

        co_return astia::error_t::enone;
    }

    /// Expose UART0 as the process console tty: registers `/dev/console`
    /// backed by the serial backend so standard streams can be opened.
    astia::core::task<void> step_console(astia::init::context&) {
        if (!astia::dev::serial_console_init(serial_console_backend()))
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }

    /// Power the USB PHY and open the host controller clocks/resets.  The USB
    /// driver module probes the EHCI controllers once userspace loads it.
    astia::core::task<void> step_usb_host(astia::init::context&) {
        astia::plat::sun4i::usb::initialize();

        co_return astia::error_t::enone;
    }

    /// Single-core port: there is no secondary CPU to bring up, so the step
    /// only publishes the boot CPU's topology state.
    astia::core::task<void> step_smp(astia::init::context&) {
        astia::arch::cpu::note_online(0);

        co_return astia::error_t::enone;
    }
} // namespace astia::boot::armv7::sun4i::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::armv7::sun4i::early::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::armv7::sun4i::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::armv7::sun4i::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::armv7::sun4i::early::step_console,
                "fs", "interrupts")
ASTIA_INIT_STEP(devices, usb_host, astia::boot::armv7::sun4i::early::step_usb_host,
                "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::armv7::sun4i::early::step_smp, "boot_info",
                "interrupts")
