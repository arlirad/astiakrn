#include <astia/arch/interrupts.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/init.hpp>
#include <astia/mm/heap.hpp>

#include "early_boot.hpp"

// ppce500 init steps for the generic kernel graph.
//
// M1 covers the boot-info handoff, the heap window and the decrementer tick
// service.  The heap window lives in identity-mapped RAM: a page can only be
// published at its own physical address until the TLB0 allocator (per-process
// 4 KiB mappings) lands, so map_backing fails cleanly once the frame
// allocator hands out a frame somewhere else.
namespace astia::boot::ppc::virt::early {
    namespace {
        bool heap_map(u64 virt, u64 phys) {
            if (virt != phys)
                return false;

            if (virt < heap_base || virt >= heap_base + heap_bytes)
                return false;

            // The early TLB1 RAM window already translates this page.
            return true;
        }
    } // namespace

    core::task<void> step_boot(init::context& ctx) {
        ctx.info = &info();

        co_return astia::error_t::enone;
    }

    core::task<void> step_paging(init::context&) {
        if (!heap_available())
            co_return astia::error_t::eio;

        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map);

        co_return astia::error_t::enone;
    }

    core::task<void> step_interrupts(init::context&) {
        co_return astia::arch::init_interrupts() ? astia::error_t::enone
                                                 : astia::error_t::eio;
    }

    /// e500 in M1 is a uniprocessor target: there are no secondary CPUs to
    /// release, so the step exists only to satisfy the scheduler's dependency.
    core::task<void> step_smp(init::context&) {
        co_return astia::error_t::enone;
    }
} // namespace astia::boot::ppc::virt::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::ppc::virt::early::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::ppc::virt::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::ppc::virt::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::ppc::virt::early::step_smp, "boot_info",
                "interrupts")
