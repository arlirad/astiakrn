#include <astia/arch/interrupts.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "early_boot.hpp"

#include <new>

// ppce500 init steps for the generic kernel graph.
//
// These steps cover the boot-info handoff, the heap window and the
// decrementer tick service.  The heap window lives in identity-mapped RAM and
// its physical range is reserved in the boot memory map, so the heap is
// backed by that window itself: the early direct map leaves it out and the
// first mapping request promotes it to large TLB1 windows.
namespace astia::boot::ppc::virt::early {
    namespace {
        bool heap_map(u64 virt, u64 phys) {
            if (virt < heap_base || virt >= heap_base + heap_bytes)
                return false;

            if (!astia::arch::kernel_page_map()->map_4k(
                    virt, virt,
                    astia::arch::page_flags::present | astia::arch::page_flags::writable |
                        astia::arch::page_flags::no_execute))
                return false;

            // The heap owns its physical window, which the boot memory map
            // already reserved; the generic heap still allocates a frame per
            // page, so give each one back instead of leaking 32 MiB.
            astia::mm::kernel_frames().release(phys, 1);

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
                                   heap_map, astia::mm::heap::unmap_kernel_page);

        co_return astia::error_t::enone;
    }

    /// The arch library used to carry inert global operator delete stubs for
    /// the heap-less bring-up image.  Both those stubs and the real allocator
    /// in mm/new.cpp were weak, so link order decided which one the generic
    /// kernel got: when the stubs won, every deallocation was dropped and the
    /// heap grew without bound.  Probe the linked definition instead of
    /// trusting the link: one allocation through the global operators must
    /// leave the heap exactly where it started.
    core::task<void> step_heap_linkage(init::context&) {
        const usz baseline = astia::mm::heap::used();

        void* probe = ::operator new(512);
        if (probe == nullptr)
            co_return astia::error_t::enomem;

        const usz allocated = astia::mm::heap::used();

        ::operator delete(probe);

        const usz released = astia::mm::heap::used();

        if (allocated <= baseline || released != baseline) {
            astia::log::context<"mm">::error(
                "global delete does not release heap memory: baseline=%u allocated=%u "
                "released=%u",
                static_cast<unsigned>(baseline), static_cast<unsigned>(allocated),
                static_cast<unsigned>(released));

            co_return astia::error_t::eio;
        }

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
ASTIA_INIT_STEP(memory, heap_linkage, astia::boot::ppc::virt::early::step_heap_linkage,
                "paging", "heap")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::ppc::virt::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::ppc::virt::early::step_smp, "boot_info",
                "interrupts")
