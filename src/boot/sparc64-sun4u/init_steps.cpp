// SPARC64 sun4u init steps for the generic kernel.
//
// The boot information is built by hand for now: QEMU sun4u has one RAM
// window and the loaded kernel image; the OpenBIOS device tree is not parsed
// yet.  Paging publishes the heap window on the TSB-backed kernel page map.

#include <astia/arch/page_map.hpp>
#include <astia/boot.hpp>
#include <astia/init.hpp>
#include <astia/mm/heap.hpp>

#include "board.hpp"

extern "C" char __image_end[];

namespace astia::boot::sparc64::sun4u {
    namespace {
        using namespace astia::plat::sparc64_sun4u;

        constexpr astia::u64 heap_base  = 0x48000000ull;
        constexpr astia::usz heap_bytes = 32 * 1024 * 1024;

        astia::boot::boot_info boot_information{};
        bool                   boot_information_ready = false;

        bool heap_map(astia::u64 virt, astia::u64 phys) {
            return astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable |
                    astia::arch::page_flags::no_execute);
        }
    } // namespace

    astia::core::task<void> step_boot(astia::init::context& ctx) {
        if (!boot_information_ready) {
            // QEMU sun4u: 128 MiB of RAM at address zero.  The map must be
            // disjoint (the frame allocator walks usable regions only and
            // does not subtract overlapping reserved ones), so the loaded
            // image splits the RAM window.
            const astia::u64 image_size =
                reinterpret_cast<astia::u64>(__image_end) - kernel_virtual_base;
            const astia::u64 image_end = 0x400000 + image_size;

            boot_information.memory.add(ram_base, 0x400000,
                                        astia::mm::memory_type::usable);
            // The loaded image (entry, trap table, TSB, stacks) is live.
            boot_information.memory.add(0x400000, image_size,
                                        astia::mm::memory_type::reserved);
            boot_information.memory.add(image_end, ram_window - image_end,
                                        astia::mm::memory_type::usable);
            boot_information_ready = true;
        }

        ctx.info = &boot_information;

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_paging(astia::init::context&) {
        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map);

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_interrupts(astia::init::context&) {
        // The %tick handler is installed by the early bring-up; the generic
        // tick service is wired when the timer hook is consumed.
        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_smp(astia::init::context&) {
        // Single CPU: secondary bring-up is not implemented.
        co_return astia::error_t::enone;
    }
} // namespace astia::boot::sparc64::sun4u

ASTIA_INIT_STEP(early, boot_info, astia::boot::sparc64::sun4u::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::sparc64::sun4u::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::sparc64::sun4u::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::sparc64::sun4u::step_smp, "boot_info",
                "interrupts")
