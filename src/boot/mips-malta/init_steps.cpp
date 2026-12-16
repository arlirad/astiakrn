// Init steps for the generic MIPS32 Malta kernel graph.
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/init.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "console.hpp"
#include "generic_boot.hpp"
#include "malta_console.hpp"

namespace astia::boot::mips::malta {
    constexpr astia::u64 heap_physical = 0x08000000ull;
    // KSEG0 + heap_physical; the layout constants are runtime values, so the
    // window is spelled out here.
    constexpr astia::u64 heap_virtual = 0x88000000ull;
    constexpr astia::usz heap_bytes   = 32_mib;

    /// The heap's backing frames must be reachable through KSEG0 in M1: only
    /// the identity window [heap_physical, heap_physical + bytes) can be
    /// wired without a TLB.  Frames outside it fail the mapping (that is the
    /// expected M1 limit, not a silent alias).
    bool heap_map(astia::u64 virt, astia::u64 phys) {
        if (virt < heap_virtual || virt >= heap_virtual + heap_bytes)
            return false;

        if (phys < heap_physical || phys >= heap_physical + heap_bytes)
            return false;

        if (virt != astia::arch::kernel_base + phys)
            return false;

        return astia::arch::kernel_page_map()->map_4k(
            virt, phys,
            astia::arch::page_flags::present | astia::arch::page_flags::writable |
                astia::arch::page_flags::no_execute);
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
