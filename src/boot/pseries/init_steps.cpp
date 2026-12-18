#include <astia/arch/context.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/ppc64/page_map.hpp>
#include <astia/arch/ppc64/timer.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/task.hpp>
#include <astia/init.hpp>
#include <astia/mm/heap.hpp>

#include "boot_handoff.hpp"
#include "console.hpp"
#include "context.hpp"
#include "generic_console.hpp"

namespace astia::boot::pseries::early {
    namespace {
        constexpr u64 heap_base  = 0x20000000ULL;
        constexpr usz heap_bytes = 32ULL * 1024 * 1024;

        /// Heap backing pages are arbitrary frames mapped into the kernel
        /// page map at their heap virtual address.
        extern "C" u64 __ppc64_syscall_stack_top;

        alignas(4096) astia::u8 user_code_page[4096];
        alignas(4096) astia::u8 user_stack_page[4096];
        alignas(16) astia::u8 syscall_stack[8192];

        /// Stage a tiny ppc64 user image (li r0,0; sc; b .) and switch to it.
        /// The user ABI marker is the syscall entry's own report; there is no
        /// synchronous write syscall in the Astia ABI yet.
        [[maybe_unused]] void enter_staged_user() {
            auto* code = reinterpret_cast<astia::u32*>(user_code_page);

            code[0] = 0x38000000; // li r0, 0
            code[1] = 0x44000002; // sc
            code[2] = 0x48000000; // b .

            const astia::u64 kernel_stack =
                reinterpret_cast<astia::u64>(syscall_stack + sizeof syscall_stack);

            const astia::u64 stack_top = __ppc64_syscall_stack_top = kernel_stack;

            astia::arch::page_map user_map =
                astia::arch::page_map::create(astia::arch::kernel_page_map());

            if (!user_map.valid())
                return;

            auto* map = &user_map;

            using astia::arch::page_flags;

            if (!map->map_4k(0x10000000, reinterpret_cast<astia::u64>(user_code_page),
                             page_flags::present | page_flags::user))
                return;

            if (!map->map_4k(0x10001000, reinterpret_cast<astia::u64>(user_stack_page),
                             page_flags::present | page_flags::user |
                                 page_flags::writable | page_flags::no_execute))
                return;

            user_map.activate();

            astia::arch::context* next = astia::arch::context_create();
            if (next == nullptr)
                return;

            if (!astia::arch::context_prepare_user_start(next, stack_top, 0x10002000,
                                                         0x10000000, 0, 0, 0))
                return;

            static astia::arch::context previous;

            astia::arch::context_switch(&previous, next);
        }

        bool heap_map(u64 virt, u64 phys) {
            static u32 mapped = 0;

            ++mapped;

            if (mapped == 1 || (mapped % 2048) == 0) {
                astia::plat::pseries::console output{0};

                output.write("ppc64-init: heap-map pages=");
                output.write_hex(mapped, 8);
                output.write_line("");
            }

            const bool mapped_ok = astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable |
                    astia::arch::page_flags::no_execute);
            if (!mapped_ok) {
                astia::plat::pseries::console output{0};

                output.write("ppc64-init: heap-map FAILED virt=0x");
                output.write_hex(virt, 16);
                output.write(" phys=0x");
                output.write_hex(phys, 16);
                output.write(" h-enter=0x");
                output.write_hex(astia::arch::ppc64::last_hash_error(), 16);
                output.write_line("");
            }

            return mapped_ok;
        }
#if defined(ASTIA_HEAP_DEBUG)
        // Canary for #745: a returning decrementer interrupt must preserve
        // every volatile register it does not own.
        core::task<void> step_dec_canary(init::context&) {
            register astia::u64 v4 asm("r4")   = 0x4444444444444444;
            register astia::u64 v5 asm("r5")   = 0x5555555555555555;
            register astia::u64 v6 asm("r6")   = 0x6666666666666666;
            register astia::u64 v7 asm("r7")   = 0x7777777777777777;
            register astia::u64 v8 asm("r8")   = 0x8888888888888888;
            register astia::u64 v9 asm("r9")   = 0x9999999999999999;
            register astia::u64 v10 asm("r10") = 0xaaaaaaaaaaaaaaaa;
            register astia::u64 v11 asm("r11") = 0xbbbbbbbbbbbbbbbb;

            asm volatile(""
                         : "+r"(v4), "+r"(v5), "+r"(v6), "+r"(v7), "+r"(v8), "+r"(v9),
                           "+r"(v10), "+r"(v11));

            const astia::u64 before = astia::arch::ppc64::decrementer_count();

            while (astia::arch::ppc64::decrementer_count() == before) {
                asm volatile("" ::: "memory");
            }

            asm volatile(""
                         : "+r"(v4), "+r"(v5), "+r"(v6), "+r"(v7), "+r"(v8), "+r"(v9),
                           "+r"(v10), "+r"(v11));

            const bool ok = v4 == 0x4444444444444444 && v5 == 0x5555555555555555 &&
                            v6 == 0x6666666666666666 && v7 == 0x7777777777777777 &&
                            v8 == 0x8888888888888888 && v9 == 0x9999999999999999 &&
                            v10 == 0xaaaaaaaaaaaaaaaa && v11 == 0xbbbbbbbbbbbbbbbb;

            astia::plat::pseries::console{0}.write_line(
                ok ? "ppc64-init: decrementer register canary=ok"
                   : "ppc64-init: decrementer register canary=FAIL");

            co_return astia::error_t::enone;
        }
#endif
    } // namespace

    core::task<void> step_boot(init::context& ctx) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step boot_info");

        ctx.info = &published_boot_info();

        co_return astia::error_t::enone;
    }

    core::task<void> step_paging(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step paging");
        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map, astia::mm::heap::unmap_kernel_page);

        // Regression for the kernel-half gap: a child address space created
        // before a kernel segment exists must still reach it after activation.
        {
            alignas(4096) static astia::u8 probe_page[4096];
            constexpr astia::u64           probe_ea = 0x30000000; // fresh 256 MiB segment

            astia::arch::page_map child =
                astia::arch::page_map::create(astia::arch::kernel_page_map());

            const bool mapped = astia::arch::kernel_page_map()->map_4k(
                probe_ea, reinterpret_cast<astia::u64>(probe_page),
                astia::arch::page_flags::present | astia::arch::page_flags::writable);

            bool reachable = false;

            if (mapped && child.valid()) {
                // The mapping call also installed the SLB entry; drop it so the
                // child's activation must propagate the segment itself.
                asm volatile("slbie %0" : : "r"(probe_ea) : "memory");
                asm volatile("isync" : : : "memory");

                child.activate();

                volatile astia::u64* probe =
                    reinterpret_cast<volatile astia::u64*>(probe_ea);

                probe[0]  = 0x5a5a5a5a;
                reachable = probe[0] == 0x5a5a5a5a;

                astia::arch::kernel_page_map()->activate();
            }

            astia::plat::pseries::console{0}.write_line(
                reachable ? "ppc64-init: kernel-half child check=ok"
                          : "ppc64-init: kernel-half child check=FAIL");
        }

        co_return astia::error_t::enone;
    }

    /// Arm the decrementer as the periodic tick source.  The ppc64 handler
    /// re-arms a 32-bit interval and the budget is effectively unbounded for
    /// the running system.
    core::task<void> step_interrupts(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step interrupts");

        u64 interval = astia::arch::ppc64::timebase_frequency() / 100;
        if (interval == 0)
            interval = 10000000;

        if (interval > 0x7fffffffull)
            interval = 0x7fffffffull;

        astia::arch::ppc64::decrementer_start(static_cast<astia::u32>(interval),
                                              0xffffffffu);
        astia::arch::ppc64::interrupts_enable();

        co_return astia::error_t::enone;
    }

    core::task<void> step_console(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step console_tty");

        const bool registered = astia::dev::serial_console_init(
            astia::plat::pseries::serial_console_backend());

        astia::plat::pseries::console{0}.write_line(
            registered ? "ppc64-init: console registered"
                       : "ppc64-init: console registration FAILED");

        if (!registered)
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }

    core::task<void> step_smp(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step smp");
        astia::plat::pseries::console{0}.write_line("ppc64-init: init steps complete");

        co_return astia::error_t::enone;
    }
} // namespace astia::boot::pseries::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::pseries::early::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::pseries::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::pseries::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::pseries::early::step_console, "fs",
                "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::pseries::early::step_smp, "boot_info",
                "interrupts")
#if defined(ASTIA_HEAP_DEBUG)
ASTIA_INIT_STEP(subsystems, dec_canary, astia::boot::pseries::early::step_dec_canary,
                "interrupts")
#endif
