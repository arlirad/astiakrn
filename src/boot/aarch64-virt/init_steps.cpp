#include <astia/arch/page_map.hpp>
#include <astia/init.hpp>
#include <astia/mm/heap.hpp>

#include "early_boot.hpp"

namespace astia::boot::aarch64::virt::early {
    namespace {
        /// Heap backing pages are freshly allocated frames mapped into the
        /// identity page map at their physical address.
        bool heap_map(astia::u64 virt, astia::u64 phys) {
            return astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable |
                    astia::arch::page_flags::no_execute);
        }
    } // namespace

    core::task<void> step_boot(init::context& ctx) {
        ctx.info = &info();

        co_return astia::error_t::enone;
    }

    /// The early entry already built and activated the identity map; publish
    /// the heap window so the generic heap step can map its frames.
    core::task<void> step_paging(init::context&) {
        constexpr astia::u64 heap_base  = 0x20000000ULL;
        constexpr astia::usz heap_bytes = 8ull * 1024 * 1024;

        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map);

        co_return astia::error_t::enone;
    }

    /// GIC/timer bring-up lands with the interrupt router; the graph only
    /// needs the step to exist for `initrd`/`proc`/`smp` ordering.
    core::task<void> step_interrupts(init::context&) {
        co_return astia::error_t::enone;
    }

    /// Secondary-CPU bring-up is the SMP milestone; single-CPU bring-up keeps
    /// the step as a no-op.
    core::task<void> step_smp(init::context&) {
        co_return astia::error_t::enone;
    }
} // namespace astia::boot::aarch64::virt::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::aarch64::virt::early::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::aarch64::virt::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::aarch64::virt::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::aarch64::virt::early::step_smp, "boot_info",
                "interrupts")
