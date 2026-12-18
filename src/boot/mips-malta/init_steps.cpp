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
    // The heap window is a reserved physical arena seen through the KSEG0
    // direct map (heap_virtual = kernel_base + heap_physical).  It is already
    // mapped, and keeping it TLB-free means exception context can touch
    // kernel heap objects (locks, signal state) without a nested TLB fault.
    bool heap_map(astia::u64 virt, astia::u64) {
        return virt >= heap_virtual && virt < heap_virtual + heap_bytes;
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
        // Direct-mapped KSEG0 window: the mapper is a no-op, so there is
        // no unmap hook.  A failed init leaves the heap unpublished
        // and the frames leaked on purpose (the boot is fatal anyway).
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
