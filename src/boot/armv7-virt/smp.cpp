#include "smp.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/log.hpp>

#include "../../proc/scheduler.hpp"
#include "board.hpp"
#include "cpu.hpp"
#include "gicv2.hpp"
#include "local_interrupts.hpp"
#include "pl011.hpp"
#include "psci.hpp"
#include "smp.hpp"

extern "C" char __vector_table[];

extern "C" void astia_armv7_secondary_entry();

namespace astia::boot::armv7::virt::smp {
    namespace {
        namespace gicv2 = astia::arch::armv7::gicv2;
        using astia::plat::armv7_virt::pl011_base;
        using astia::plat::armv7_virt::pl011_clock;
        using astia::plat::armv7_virt::pl011_uart;

        /// Everything a secondary needs before it has its own stack and
        /// translation regime.  The boot CPU fills one per secondary; the
        /// MMU is still off when the trampoline reads it, which works
        /// because the image is identity mapped.
        struct secondary_context {
            /// Must stay first: the trampoline loads sp from it.
            u32 stack_top         = 0;
            u32 cpu_index         = 0;
            u32 mpidr             = 0;
            u32 ttbr0             = 0;
            u32 ttbcr             = 0;
            u32 dacr              = 0;
            u32 sctlr             = 0;
            u32 gic_cpu_interface = 0;
        };

        alignas(8) u8 secondary_stacks[max_secondaries][stack_bytes];
        secondary_context contexts[max_secondaries];

        /// Serialises the one-line online report when several secondaries
        /// arrive at once.
        astia::atomic<u32> console_lock{0};

        [[nodiscard]] u32 read_mpidr() {
            u32 value = 0;

            __asm__ volatile("mrc p15, 0, %0, c0, c0, 5" : "=r"(value));

            return value;
        }

        [[nodiscard]] u32 read_ttbr0() {
            u32 value = 0;

            __asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(value));

            return value;
        }

        [[nodiscard]] u32 read_ttbcr() {
            u32 value = 0;

            __asm__ volatile("mrc p15, 0, %0, c2, c0, 2" : "=r"(value));

            return value;
        }

        [[nodiscard]] u32 read_dacr() {
            u32 value = 0;

            __asm__ volatile("mrc p15, 0, %0, c3, c0, 0" : "=r"(value));

            return value;
        }

        [[nodiscard]] u32 read_sctlr() {
            u32 value = 0;

            __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(value));

            return value;
        }

        void write_ttbr0(u32 value) {
            __asm__ volatile("mcr p15, 0, %0, c2, c0, 0" : : "r"(value) : "memory");
        }

        void write_ttbcr(u32 value) {
            __asm__ volatile("mcr p15, 0, %0, c2, c0, 2" : : "r"(value) : "memory");
        }

        void write_dacr(u32 value) {
            __asm__ volatile("mcr p15, 0, %0, c3, c0, 0" : : "r"(value) : "memory");
        }

        void write_sctlr(u32 value) {
            __asm__ volatile("mcr p15, 0, %0, c1, c0, 0" : : "r"(value) : "memory");
        }

        [[nodiscard]] bool caches_enabled(u32 sctlr) {
            return (sctlr & (1u << 2)) != 0; // SCTLR.C
        }

        /// Clean `bytes` of boot-CPU data to the point of coherency so a
        /// secondary that starts with its caches disabled observes it.
        void clean_to_poc(const void* address, usz bytes) {
            u32 ctr = 0;

            __asm__ volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(ctr));

            const u32 line = 4u << ((ctr >> 16) & 0xfu);
            const u32 mask = line - 1;

            u32       cursor = reinterpret_cast<u32>(address) & ~mask;
            const u32 end =
                (reinterpret_cast<u32>(address) + static_cast<u32>(bytes) + mask) & ~mask;

            for (; cursor < end; cursor += line) {
                // DCCMVAC: clean data cache line to point of coherency.
                __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" : : "r"(cursor) : "memory");
            }

            __asm__ volatile("dsb" ::: "memory");
        }

        void log_online(u32 index, u32 mpidr) {
            while (console_lock.exchange(1, astia::memory_order::acquire) != 0) {
                astia::arch::cpu::relax();
            }

            pl011_uart console{pl011_base};

            console.write("smp: cpu=");
            console.write_hex(index, 8);
            console.write(" online mpidr=0x");
            console.write_hex(mpidr, 8);
            console.write_line("");

            console_lock.store(0, astia::memory_order::release);
        }
    } // namespace
} // namespace astia::boot::armv7::virt::smp

namespace astia::boot::armv7::virt::smp {
    // Secondary C++ continuation: the trampoline already installed the SVC
    // stack and TPIDRPRW, so arch services that key off cpu_index() work from
    // here on.  extern "C" keeps the symbol the trampoline branches to.
    extern "C" [[noreturn]] void astia_armv7_secondary_main(secondary_context* context) {
        using namespace astia;

        // Adopt the boot CPU's translation regime before touching anything
        // that is not identity mapped.
        write_ttbcr(context->ttbcr);
        write_ttbr0(context->ttbr0);
        write_dacr(context->dacr);
        __asm__ volatile("dsb\n\tisb" ::: "memory");

        __asm__ volatile("mcr p15, 0, %0, c8, c7, 0" : : "r"(0) : "memory"); // TLBIALL
        __asm__ volatile("dsb\n\tisb" ::: "memory");

        write_sctlr(context->sctlr);
        __asm__ volatile("isb" ::: "memory");

        arch::armv7::cpu::install_vector_base(__vector_table);

        (void) arch::armv7::gicv2::initialize_cpu_interface(context->gic_cpu_interface);
        (void) arch::armv7::smp::configure_local_interrupts(context->cpu_index,
                                                            context->mpidr);

        arch::cpu::note_online(context->cpu_index);

        log_online(context->cpu_index, context->mpidr);

        arch::cpu::interrupts();

        // The boot CPU publishes this CPU's scheduler state from the
        // scheduler init step; until then there is nothing to run.
        while (!arch::armv7::smp::scheduler_ready()) {
            arch::cpu::relax();
        }

        // The tick service now exists: this core programs its own banked
        // timer PPI before entering idle.
        (void) arch::armv7::smp::arm_local_timer();

        if (proc::scheduler::start_cpu(context->cpu_index)) {
            while (true) {
                arch::cpu::halt();

                if (arch::cpu::consume_reschedule() || arch::cpu::consume_should_yield())
                    proc::scheduler::yield();
            }
        }

        while (true) {
            arch::cpu::halt();
        }
    }

    bool start(const boot_info& info, u32& online) {
        online = astia::arch::platform::online_cpu_count();

        if (info.cpu_count <= 1)
            return true;

        if (!info.psci.present) {
            astia::log::error("smp: %u CPUs described but no /psci node", info.cpu_count);

            return false;
        }

        astia::plat::armv7_virt::psci::configure(info.psci.smc,
                                                 info.psci.cpu_on_function);

        // The scheduler numbers the boot CPU 0, so a tree whose first CPU is
        // a different core cannot be mapped onto the logical indices.
        const u32 boot_mpidr = read_mpidr() & 0x00ffffffu;

        if ((info.cpus[0].mpidr & 0x00ffffffu) != boot_mpidr)
            astia::log::warning("smp: boot mpidr=0x%x but FDT cpu0=0x%x", boot_mpidr,
                                info.cpus[0].mpidr);

        const u32 ttbr0 = read_ttbr0();
        const u32 ttbcr = read_ttbcr();
        const u32 dacr  = read_dacr();
        const u32 sctlr = read_sctlr();

        astia::plat::armv7_virt::pl011_uart console{astia::plat::armv7_virt::pl011_base};

        console.initialize(static_cast<u32>(astia::plat::armv7_virt::pl011_clock));

        u32 started = 0;

        for (u32 index = 1; index < info.cpu_count; ++index) {
            if (index - 1 >= max_secondaries)
                break;

            secondary_context& context = contexts[index - 1];

            context = secondary_context{};
            context.stack_top =
                reinterpret_cast<u32>(&secondary_stacks[index - 1][0]) + stack_bytes;
            context.cpu_index         = index;
            context.mpidr             = info.cpus[index].mpidr;
            context.ttbr0             = ttbr0;
            context.ttbcr             = ttbcr;
            context.dacr              = dacr;
            context.sctlr             = sctlr;
            context.gic_cpu_interface = static_cast<u32>(info.gic_cpu_interface.base);

            if (caches_enabled(sctlr))
                clean_to_poc(&context, sizeof context);
            else
                __asm__ volatile("dsb" ::: "memory");

            const i32 status = astia::plat::armv7_virt::psci::cpu_on(
                info.cpus[index].mpidr,
                reinterpret_cast<u32>(&astia_armv7_secondary_entry),
                reinterpret_cast<u32>(&context));
            if (status != 0) {
                astia::log::warning("smp: cpu=%u mpidr=0x%x cpu_on status=%d", index,
                                    info.cpus[index].mpidr, status);

                continue;
            }

            ++started;
        }

        if (started == 0)
            return true;

        const u64  start_ns = astia::arch::timer_ns();
        const bool timed    = start_ns != 0;
        const u64  deadline = start_ns + 5'000'000'000ull;
        u64        spins    = 0;

        while (astia::arch::platform::online_cpu_count() < 1 + started) {
            if (timed ? astia::arch::timer_ns() >= deadline : spins++ > 200000000u) {
                astia::log::error("smp: timed out with %u/%u CPUs online",
                                  astia::arch::platform::online_cpu_count(), 1 + started);

                online = astia::arch::platform::online_cpu_count();

                return false;
            }

            astia::arch::cpu::relax();
        }

        online = astia::arch::platform::online_cpu_count();

        return online >= 1 + started;
    }
} // namespace astia::boot::armv7::virt::smp
