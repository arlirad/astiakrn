#include <astia/arch/page_map.hpp>
#include <astia/hw/uart16550.hpp>
#include <astia/init.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "../../dev/console.hpp"
#include "board.hpp"
#include "boot_state.hpp"
#include "smp.hpp"

// Generic init steps the RISC-V port must register: the boot information
// handoff, the heap virtual window on top of the kernel page map, and the
// interrupt controller the early entry already armed.
namespace astia::boot::riscv64::virt::early {
    namespace {
        /// Heap backing pages are freshly allocated frames mapped into the
        /// kernel identity map at their physical address.
        bool heap_map(astia::u64 virt, astia::u64 phys) {
            return astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable |
                    astia::arch::page_flags::no_execute);
        }
    } // namespace

    core::task<void> step_boot_info(init::context& ctx) {
        ctx.info = astia::boot::riscv64::virt::published_boot_info();

        co_return ctx.info != nullptr ? astia::error_t::enone : astia::error_t::eio;
    }

    core::task<void> step_paging(init::context&) {
        // Kernel low-half window (Sv39 slot 64), shared by every address
        // space through page_map::create(parent); the physical frames come
        // from the generic frame allocator.
        constexpr astia::u64 heap_base  = 0x0000001000000000ULL;
        constexpr astia::usz heap_bytes = 32_mib;

        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map, astia::mm::heap::unmap_kernel_page);

        // Each address space owns its page tables: a bounded create/map/
        // destroy cycle must return every frame to the allocator.  This is
        // the regression check for the arena -> frame allocator switchover.
        const astia::usz frames_before = astia::mm::kernel_frames().available_frames();

        for (astia::u32 round = 0; round < 32; ++round) {
            astia::arch::page_map map =
                astia::arch::page_map::create(astia::arch::kernel_page_map());

            if (!map.valid() ||
                !map.map_4k(0xFFFFFFC080000000ULL + round * 0x2000ULL, 0x88000000ULL,
                            astia::arch::page_flags::present |
                                astia::arch::page_flags::writable |
                                astia::arch::page_flags::user))
                co_return astia::error_t::eio;
        }

        if (astia::mm::kernel_frames().available_frames() != frames_before)
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }

    namespace {
        /// Diagnostic console over the NS16550A MMIO block for platforms
        /// whose serial port is not exposed as a 16550 tty driver.
        class uart_console_backend final : public astia::dev::console_backend {
            public:
            bool write_byte(astia::u8 byte) override {
                const char text[2]{static_cast<char>(byte), '\0'};

                console_.write(text);

                return true;
            }

            private:
            astia::hw::uart16550 console_{astia::plat::riscv64_virt::uart_base};
        };

        uart_console_backend console_backend;
    } // namespace

    core::task<void> step_console_tty(init::context&) {
        co_return astia::dev::serial_console_init(&console_backend)
            ? astia::error_t::enone
            : astia::error_t::eio;
    }

    core::task<void> step_smp(init::context&) {
        co_return astia::arch::riscv64::smp::start_harts() ? astia::error_t::enone
                                                           : astia::error_t::eio;
    }

    core::task<void> step_interrupts(init::context&) {
        // stvec, the PLIC and the SBI timer are already armed by the early
        // entry before kmain_entry.
        co_return astia::error_t::enone;
    }
} // namespace astia::boot::riscv64::virt::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::riscv64::virt::early::step_boot_info)
ASTIA_INIT_STEP(memory, paging, astia::boot::riscv64::virt::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::riscv64::virt::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::riscv64::virt::early::step_smp, "boot_info",
                "interrupts")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::riscv64::virt::early::step_console_tty,
                "fs", "interrupts")
