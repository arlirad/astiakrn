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
#include "psci.hpp"

extern "C" char __vector_table[];

extern "C" void astia_armv7_secondary_entry();

namespace astia::boot::armv7::virt::smp {
    namespace {
        namespace gicv2 = astia::arch::armv7::gicv2;

        /// Guards the bottom of every secondary stack.  The bring-up stack is
        /// only used until the CPU switches to its idle thread, and the entry
        /// path checks the canary before entering the scheduler.
        constexpr u32 stack_canary = 0x5a5aa5a5;

        /// MPIDR bits the PSCI target and the FDT `reg` share (Aff2:Aff0).
        constexpr u32 affinity_mask = 0x00ffffff;

        /// PSCI return codes that mean the target CPU does not exist on this
        /// machine: NOT_SUPPORTED and INVALID_PARAMETERS.  The device tree can
        /// describe more CPUs than QEMU's `-smp` actually provides, and that is
        /// a tree/machine mismatch, not a bring-up bug.
        constexpr i32 psci_not_supported      = -1;
        constexpr i32 psci_invalid_parameters = -2;

        const char* describe_bringup(astia::arch::armv7::smp::bringup_state state) {
            using state_type = astia::arch::armv7::smp::bringup_state;

            switch (state) {
            case state_type::pending:
                return "pending";
            case state_type::online:
                return "online";
            case state_type::gic_interface_failed:
                return "gic cpu interface";
            case state_type::local_interrupts_failed:
                return "local interrupts";
            case state_type::timer_failed:
                return "timer ppi";
            case state_type::vector_base_failed:
                return "vector base";
            }

            return "unknown";
        }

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

        /// FDT slot of each logical CPU; cpu_order[0] is the boot CPU.
        u32 cpu_order[max_cpus]{};
        u32 cpu_total = 0;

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
            return (sctlr & ((1u << 2) | (1u << 12))) != 0; // SCTLR.C | SCTLR.I
        }

        /// Invalidate this CPU's instruction and data caches before it turns
        /// them on: reset leaves them invalid, but the enable must not rely
        /// on that.
        void invalidate_caches() {
            u32 clidr = 0;

            __asm__ volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(clidr));

            for (u32 level = 0; level < 7; ++level) {
                const u32 type = (clidr >> (level * 3)) & 0x7u;

                if (type != 2 && type != 4) // data or unified
                    continue;

                __asm__ volatile("mcr p15, 2, %0, c0, c0, 0"
                                 :
                                 : "r"(level << 1)
                                 : "memory");
                __asm__ volatile("isb");

                u32 ccsidr = 0;

                __asm__ volatile("mrc p15, 1, %0, c0, c0, 0" : "=r"(ccsidr));

                const u32 line = ((ccsidr >> 0) & 0x7u) + 4;
                const u32 ways = ((ccsidr >> 3) & 0x3ffu) + 1;
                const u32 sets = ((ccsidr >> 13) & 0x7fffu) + 1;

                for (u32 way = 0; way < ways; ++way) {
                    for (u32 set = 0; set < sets; ++set) {
                        const u32 value = (way << 30) | (set << line) | (level << 1);

                        // DCISW: invalidate data cache by set/way.
                        __asm__ volatile("mcr p15, 0, %0, c7, c6, 2"
                                         :
                                         : "r"(value)
                                         : "memory");
                    }
                }
            }

            __asm__ volatile("mcr p15, 0, %0, c7, c5, 0"
                             :
                             : "r"(0)
                             : "memory"); // ICIALLU
            __asm__ volatile("dsb\n\tisb" ::: "memory");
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

        if (caches_enabled(context->sctlr))
            invalidate_caches();

        // Install the vector base before the MMU comes on (SCTLR.M is part of
        // the adopted value): with SCTLR.V cleared an exception in between
        // would vector through whatever VBAR this core still holds.
        arch::armv7::cpu::install_vector_base(__vector_table);

        write_sctlr(context->sctlr);
        __asm__ volatile("isb" ::: "memory");

        const u32 index = context->cpu_index;

        // Local bring-up runs with IRQs still masked; every failure is
        // reported to the boot CPU before this core parks, so start() can
        // fail instead of silently running with a half-configured CPU.
        auto failed = [index](arch::armv7::smp::bringup_state state) {
            arch::armv7::smp::report_bringup(index, state);

            arch::cpu::nointerrupts();

            while (true) {
                arch::cpu::halt();
            }
        };

        // The MMU enable must not have disturbed the vector base.
        if (arch::armv7::cpu::read_vector_base() !=
            reinterpret_cast<u32>(__vector_table))
            failed(arch::armv7::smp::bringup_state::vector_base_failed);

        if (!arch::armv7::gicv2::initialize_cpu_interface(context->gic_cpu_interface))
            failed(arch::armv7::smp::bringup_state::gic_interface_failed);

        if (!arch::armv7::smp::configure_local_interrupts(index, context->mpidr))
            failed(arch::armv7::smp::bringup_state::local_interrupts_failed);

        // The tick service was configured before the secondaries were
        // released, so this core programs its banked timer PPI now.  IRQs
        // are still masked, so the first tick is taken after the report.
        if (!arch::armv7::smp::arm_local_timer())
            failed(arch::armv7::smp::bringup_state::timer_failed);

        arch::cpu::note_online(index);
        arch::armv7::smp::report_bringup(index, arch::armv7::smp::bringup_state::online);

        arch::cpu::interrupts();

        // The boot CPU publishes this CPU's scheduler state from the
        // scheduler init step; until then there is nothing to run.
        while (!arch::armv7::smp::scheduler_ready()) {
            arch::cpu::relax();
        }

        // The bring-up stack is about to be left behind; a clobbered canary
        // means it overflowed and the scheduler handoff cannot be trusted.
        if (*reinterpret_cast<volatile u32*>(
                &secondary_stacks[context->cpu_index - 1][0]) != stack_canary) {
            arch::cpu::nointerrupts();

            while (true) {
                arch::cpu::halt();
            }
        }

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

        // QEMU may start any CPU as the boot CPU; the scheduler always calls
        // it logical CPU 0, so locate it by MPIDR and compact the rest.
        const u32 boot_affinity = read_mpidr() & affinity_mask;
        u32       boot_slot     = info.cpu_count;

        for (u32 index = 0; index < info.cpu_count; ++index) {
            if ((info.cpus[index].mpidr & affinity_mask) == boot_affinity) {
                boot_slot = index;

                break;
            }
        }

        if (boot_slot >= info.cpu_count) {
            astia::log::error("smp: boot CPU mpidr=0x%x is not in the device tree",
                              boot_affinity);

            return false;
        }

        cpu_total              = 0;
        cpu_order[cpu_total++] = boot_slot;

        for (u32 index = 0; index < info.cpu_count; ++index) {
            if (index != boot_slot)
                cpu_order[cpu_total++] = index;
        }

        astia::log::info("smp: boot cpu=0 mpidr=0x%x cpus=%u", boot_affinity,
                         info.cpu_count);

        const u32 ttbr0 = read_ttbr0();
        const u32 ttbcr = read_ttbcr();
        const u32 dacr  = read_dacr();
        const u32 sctlr = read_sctlr();

        u32 started  = 0;
        u32 absent   = 0;
        u32 failed   = 0;
        u32 launched = 0; // bitmap of logical CPUs PSCI accepted

        for (u32 logical = 1; logical < cpu_total; ++logical) {
            const u32 slot  = cpu_order[logical];
            const u32 mpidr = info.cpus[slot].mpidr & affinity_mask;

            secondary_context& context = contexts[logical - 1];

            context = secondary_context{};
            context.stack_top =
                reinterpret_cast<u32>(&secondary_stacks[logical - 1][0]) + stack_bytes;
            context.cpu_index         = logical;
            context.mpidr             = mpidr;
            context.ttbr0             = ttbr0;
            context.ttbcr             = ttbcr;
            context.dacr              = dacr;
            context.sctlr             = sctlr;
            context.gic_cpu_interface = static_cast<u32>(info.gic_cpu_interface.base);

            *reinterpret_cast<volatile u32*>(&secondary_stacks[logical - 1][0]) =
                stack_canary;

            __asm__ volatile("dsb" ::: "memory");

            if (caches_enabled(sctlr))
                clean_to_poc(&context, sizeof context);
            else
                __asm__ volatile("dsb" ::: "memory");

            const i32 status = astia::plat::armv7_virt::psci::cpu_on(
                mpidr, reinterpret_cast<u32>(&astia_armv7_secondary_entry),
                reinterpret_cast<u32>(&context));
            if (status != 0) {
                if (status == psci_not_supported || status == psci_invalid_parameters) {
                    astia::log::warning(
                        "smp: cpu=%u mpidr=0x%x not present (cpu_on status=%d)", logical,
                        mpidr, status);
                    ++absent;

                    continue;
                }

                astia::log::error("smp: cpu=%u mpidr=0x%x cpu_on status=%d", logical,
                                  mpidr, status);
                ++failed;

                continue;
            }

            launched |= 1u << logical;

            ++started;
        }

        // Only NOT_SUPPORTED and INVALID_PARAMETERS mean "this CPU does not
        // exist"; any other code is a real failure to bring up a CPU the
        // machine claims to have.
        if (failed != 0) {
            astia::log::error("smp: started %u/%u secondary CPUs", started,
                              started + failed);

            return false;
        }

        if (started == 0) {
            astia::log::warning("smp: degraded to UP, only the boot CPU is present");

            online = astia::arch::platform::online_cpu_count();

            return true;
        }

        if (absent != 0)
            astia::log::warning("smp: %u CPUs in the device tree are not present",
                                absent);

        const u64  start_ns  = astia::arch::timer_ns();
        const bool timed     = start_ns != 0;
        const u64  deadline  = start_ns + 5'000'000'000ull;
        u64        spins     = 0;
        u32        announced = 0;

        // Announce each CPU as it appears: a single writer keeps the console
        // lines whole and in order.
        auto announce = [&]() {
            for (u32 logical = 0; logical < cpu_total; ++logical) {
                const u32 bit = 1u << logical;

                if ((announced & bit) != 0 ||
                    !astia::arch::armv7::smp::cpu_online(logical))
                    continue;

                announced |= bit;

                astia::log::info("smp: cpu=%u online mpidr=0x%x", logical,
                                 info.cpus[cpu_order[logical]].mpidr & affinity_mask);
            }
        };

        while (true) {
            announce();

            bool all_online = true;

            for (u32 logical = 1; logical < cpu_total; ++logical) {
                // A CPU PSCI reported as absent was never started; there is
                // no handshake to wait for.
                if ((launched & (1u << logical)) == 0)
                    continue;

                const astia::arch::armv7::smp::bringup_state state =
                    astia::arch::armv7::smp::bringup_of(logical);

                if (state == astia::arch::armv7::smp::bringup_state::online)
                    continue;

                if (state == astia::arch::armv7::smp::bringup_state::pending) {
                    all_online = false;

                    continue;
                }

                astia::log::error("smp: cpu=%u bring-up failed (%s)", logical,
                                  describe_bringup(state));

                online = astia::arch::platform::online_cpu_count();

                return false;
            }

            if (all_online)
                break;

            if (timed ? astia::arch::timer_ns() >= deadline : spins++ > 200000000u) {
                astia::log::error("smp: timed out with %u/%u CPUs online",
                                  astia::arch::platform::online_cpu_count(), 1 + started);

                online = astia::arch::platform::online_cpu_count();

                return false;
            }

            astia::arch::cpu::relax();
        }

        announce();

        // Prove the reschedule SGI reaches every secondary.  Online alone
        // does not: it happens before any IPI is sent, and a timer interrupt
        // could hide a lost one later.
        u32 delivered = 0;

        for (u32 logical = 1; logical < cpu_total; ++logical) {
            if (!astia::arch::armv7::smp::cpu_online(logical))
                continue;

            const u32 before = astia::arch::armv7::smp::ipi_count(logical);
            const u32 target = astia::arch::armv7::smp::gic_target(logical);

            if (target == 0) {
                astia::log::error("smp: cpu=%u has no GIC target", logical);

                continue;
            }

            gicv2::send_sgi(gicv2::reschedule_sgi, static_cast<u8>(target));

            const u64 probe_deadline = astia::arch::timer_ns() + 1'000'000'000ull;
            u64       probe_spins    = 0;

            while (astia::arch::armv7::smp::ipi_count(logical) == before) {
                if (timed ? astia::arch::timer_ns() >= probe_deadline
                          : probe_spins++ > 20000000u)
                    break;

                astia::arch::cpu::relax();
            }

            if (astia::arch::armv7::smp::ipi_count(logical) != before)
                ++delivered;
        }

        astia::log::info("smp: ipi delivered=%u/%u", delivered, started);

        online = astia::arch::platform::online_cpu_count();

        return delivered == started && online >= 1 + started;
    }
} // namespace astia::boot::armv7::virt::smp
