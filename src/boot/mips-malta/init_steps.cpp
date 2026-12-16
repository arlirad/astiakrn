// Init steps for the generic MIPS32 Malta kernel graph.
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "console.hpp"
#include "generic_boot.hpp"
#include "malta_console.hpp"

using logs = astia::log::context<"boot">::child<"mips">;

namespace astia::boot::mips::malta {
    // KSEG2 TLB window: unlike KSEG0, it can map frames from arbitrary
    // physical addresses, which is what the heap allocator hands out.
    constexpr astia::u64 heap_virtual = 0xc8000000ull;
    constexpr astia::usz heap_bytes   = 32_mib;

    bool heap_map(astia::u64 virt, astia::u64 phys) {
        const bool mapped = astia::arch::kernel_page_map()->map_4k(
            virt, phys,
            astia::arch::page_flags::present | astia::arch::page_flags::writable |
                astia::arch::page_flags::no_execute);

        if (!mapped)
            logs::error("heap map failed virt=%llx phys=%llx",
                        static_cast<unsigned long long>(virt),
                        static_cast<unsigned long long>(phys));

        return mapped;
    }

    /// Frames are reachable in KSEG0: physical p is at kernel_base + p.  The
    /// frame allocator places its metadata by physical address and then
    /// dereferences it, so configure this before the frames step runs (the
    /// generic identity access would use the unmapped USEG address).
    void* direct_access(astia::u64 physical) {
        return reinterpret_cast<void*>(
            static_cast<astia::usz>(astia::arch::kernel_base + physical));
    }

    astia::u64 direct_physical(const void* address) {
        return reinterpret_cast<astia::u64>(address) - astia::arch::kernel_base;
    }

    astia::core::task<void> step_boot(astia::init::context& ctx) {
        ctx.info = &info();

        astia::mm::kernel_frames().configure_access(direct_access, direct_physical);

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_paging(astia::init::context&) {
        astia::mm::heap::configure(reinterpret_cast<void*>(heap_virtual), heap_bytes,
                                   heap_map);

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_interrupts(astia::init::context&) {
        co_return astia::arch::init_interrupts() ? astia::error_t::enone
                                                 : astia::error_t::eio;
    }

    astia::core::task<void> step_console(astia::init::context&) {
        co_return astia::dev::serial_console_init(
            astia::plat::mips_malta::console_backend())
            ? astia::error_t::enone
            : astia::error_t::eio;
    }

    /// M1 is uniprocessor.  The step exists because later steps name it as a
    /// dependency; SMP bring-up is a separate milestone.
    astia::core::task<void> step_smp(astia::init::context&) {
        co_return astia::error_t::enone;
    }
} // namespace astia::boot::mips::malta

ASTIA_INIT_STEP(early, boot_info, astia::boot::mips::malta::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::mips::malta::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::mips::malta::step_interrupts, "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::mips::malta::step_console, "fs",
                "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::mips::malta::step_smp, "boot_info",
                "interrupts")
