#include <astia/arch/page_map.hpp>
#include <astia/common.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "kernel_tlb.hpp"
#include "page_table.hpp"
#include "timer.hpp"
#include "tlb.hpp"

// Arch init steps for the generic Malta kernel.

namespace astia::boot::malta::early {
    namespace {
        // KSEG2 is TLB-mapped in 32-bit compatible mode, so the generic heap
        // is not limited by the KSEG0 direct window or the TLB entry count
        // (the software table + refill back it).  The address must be
        // sign-extended: MIPS64 requires bits 63:32 to equal bit 31 of a
        // KSEG address, and 0x00000000c8000000 is an address error.
        constexpr u64 heap_base  = 0xffffffffc8000000ull;
        constexpr usz heap_bytes = 16_mib;

        // Debug guard: a frame handed out twice aliases two virtual pages
        // onto one physical page and silently corrupts heap metadata.  The
        // bitmap covers the 256 MiB Malta RAM window.
        constexpr u32 tracked_limit_bytes = 0x10000000;
        constexpr u32 tracked_frames      = tracked_limit_bytes / 4096;
        u64           frame_bitmap[tracked_frames / 64];

        bool frame_taken(u64 frame) {
            const u32 index = static_cast<u32>(frame / 4096);
            if (index >= tracked_frames)
                return false;

            const u64 bit = 1ull << (index % 64);

            if ((frame_bitmap[index / 64] & bit) != 0)
                return true;

            frame_bitmap[index / 64] |= bit;

            return false;
        }

        u64 allocate_frame(void*, u32 pages) {
            const auto frame = mm::kernel_frames().alloc(pages, mm::frame_flags::zeroed);

            if (frame == mm::allocator::invalid_frame)
                return 0;

            for (u32 page = 0; page < pages; ++page) {
                if (frame_taken(frame + static_cast<u64>(page) * 4096)) {
                    astia::log::print(astia::log::level::error,
                                      "frame allocator handed out a frame twice");
                    astia::log::flush();

                    while (true) {
                        __asm__ volatile("wait");
                    }
                }
            }

            return frame;
        }

        void release_frame(void*, u64 physical, u32 pages) {
            mm::kernel_frames().release(physical, pages);
        }

        bool heap_map(u64 virtual_address, u64 physical_address) {
            auto* map = arch::kernel_page_map();

            return map != nullptr &&
                   map->map_4k(virtual_address, physical_address,
                               arch::page_flags::present | arch::page_flags::writable);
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
        const arch::mips::page_allocator allocator{nullptr, allocate_frame,
                                                   release_frame};

        if (!arch::mips::kernel_tlb_initialize(allocator, arch::mips64::tlb::backend()))
            co_return error_t::eio;

        mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes, heap_map);

        co_return error_t::enone;
    }
} // namespace astia::boot::malta::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::malta::early::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::malta::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::malta::early::step_interrupts, "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::malta::early::step_smp, "boot_info",
                "interrupts")
