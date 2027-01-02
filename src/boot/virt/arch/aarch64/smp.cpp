#include "smp.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/atomic.hpp>

#include "gic.hpp"
#include "port.hpp"
#include "psci.hpp"

#if defined(ASTIA_AARCH64_GENERIC)
#include "../../proc/scheduler.hpp"
#endif

extern "C" char              __vector_table[];
extern "C" void              astia_aarch64_secondary_entry(astia::u64 context);
extern "C" [[noreturn]] void astia_aarch64_secondary_main(astia::u64 context_address);

namespace astia::boot::aarch64::virt::smp {
    namespace {
        namespace gicv3 = astia::arch::aarch64::gicv3;

        constexpr u64 sctlr_m   = 1ull << 0;
        constexpr u64 sctlr_c   = 1ull << 2;
        constexpr u64 sctlr_i   = 1ull << 12;
        constexpr u64 sctlr_wxn = 1ull << 19;
        constexpr u64 sctlr_e0e = 1ull << 24;
        constexpr u64 sctlr_ee  = 1ull << 25;

        /// Everything a secondary needs before it has a translation regime.
        /// The boot CPU cleans this structure to the point of coherency before
        /// CPU_ON so the caches-off entry path reads real memory.
        struct secondary_context {
            u64 stack_top    = 0; ///< Offset 0: read by smp_entry.S.
            u64 ttbr0        = 0;
            /// The boot CPU's TCR enables TTBR1 walks once the high-half
            /// direct map exists, so a secondary must install the same TTBR1
            /// root or every high-half access walks an UNKNOWN table.
            u64 ttbr1        = 0;
            u64 tcr          = 0;
            u64 mair         = 0;
            u64 vector_table = 0;
            u64 gicr_base    = 0;
            u64 gicr_size    = 0;
            u64 gicd_base    = 0;
            u64 gicd_size    = 0;
            u32 cpu_index    = 0;
            u32 reserved     = 0;
        };

        alignas(16) u8 secondary_stacks[max_secondaries][stack_bytes];
        secondary_context contexts[max_secondaries];
        cpu_result*       result_table    = nullptr;
        u32               result_capacity = 0;

        u32                boot_affinity_value = 0;
        u32                secondary_affinity[max_secondaries]{};
        u32                secondary_total = 0;
        astia::atomic<u32> ipi_received[max_cpus];

        [[nodiscard]] u64 read_mpidr() {
            u64 value = 0;

            __asm__ volatile("mrs %0, mpidr_el1" : "=r"(value));

            return value;
        }

        [[nodiscard]] u64 read_ttbr0() {
            u64 value = 0;

            __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(value));

            return value;
        }

        [[nodiscard]] u64 read_ttbr1() {
            u64 value = 0;

            __asm__ volatile("mrs %0, ttbr1_el1" : "=r"(value));

            return value;
        }

        [[nodiscard]] u64 read_tcr() {
            u64 value = 0;

            __asm__ volatile("mrs %0, tcr_el1" : "=r"(value));

            return value;
        }

        [[nodiscard]] u64 read_mair() {
            u64 value = 0;

            __asm__ volatile("mrs %0, mair_el1" : "=r"(value));

            return value;
        }

        [[nodiscard]] u64 read_sctlr() {
            u64 value = 0;

            __asm__ volatile("mrs %0, sctlr_el1" : "=r"(value));

            return value;
        }

        void write_ttbr0(u64 value) {
            __asm__ volatile("msr ttbr0_el1, %0" : : "r"(value) : "memory");
        }

        void write_ttbr1(u64 value) {
            __asm__ volatile("msr ttbr1_el1, %0" : : "r"(value) : "memory");
        }

        void write_tcr(u64 value) {
            __asm__ volatile("msr tcr_el1, %0" : : "r"(value) : "memory");
        }

        void write_mair(u64 value) {
            __asm__ volatile("msr mair_el1, %0" : : "r"(value) : "memory");
        }

        void write_sctlr(u64 value) {
            __asm__ volatile("msr sctlr_el1, %0" : : "r"(value) : "memory");
        }

        void write_vbar(u64 value) {
            __asm__ volatile("msr vbar_el1, %0" : : "r"(value) : "memory");
        }

        void dsb_sy() {
            __asm__ volatile("dsb sy" : : : "memory");
        }

        void isb() {
            __asm__ volatile("isb" : : : "memory");
        }

        void tlbi_vmalle1() {
            __asm__ volatile("tlbi vmalle1" : : : "memory");
        }

        [[nodiscard]] u32 data_cache_line_bytes() {
            u64 ctr = 0;

            __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));

            return 4u << ((ctr >> 16) & 0xfu);
        }

        /// Clean a range to the point of coherency so a CPU that starts with
        /// its data cache disabled observes the boot CPU's writes.
        void clean_data_cache(const void* address, usz bytes) {
            const u32 line = data_cache_line_bytes();
            const u64 mask = static_cast<u64>(line) - 1;

            const u64 begin = reinterpret_cast<u64>(address) & ~mask;
            const u64 end   = (reinterpret_cast<u64>(address) + bytes + mask) & ~mask;

            for (u64 cursor = begin; cursor < end; cursor += line) {
                __asm__ volatile("dc civac, %0" : : "r"(cursor) : "memory");
            }

            dsb_sy();
        }
    } // namespace

    bool is_boot_cpu() {
        return gicv3::affinity_from_mpidr(read_mpidr()) == boot_affinity_value;
    }

    void handle_secondary_irq() {
        namespace irq = astia::arch::aarch64::irq;

        const u32 iar   = gicv3::acknowledge();
        const u32 intid = iar & irq::intid_mask;

        if (intid == irq::spurious_intid)
            return;

        if (intid == gicv3::ipi_sgi_id) {
            const u32 affinity = gicv3::affinity_from_mpidr(read_mpidr());
            if (affinity < max_cpus)
                (void) ipi_received[affinity].add_fetch(1, memory_order::acq_rel);
        }

        gicv3::complete(iar);
    }

    u32 broadcast_ipi() {
        u32 sent = 0;

        for (u32 index = 0; index < secondary_total; ++index) {
            gicv3::send_sgi(secondary_affinity[index], gicv3::ipi_sgi_id);
            ++sent;
        }

        return sent;
    }

    u32 ipi_count(u32 affinity) {
        return affinity < max_cpus ? ipi_received[affinity].load(memory_order::acquire)
                                   : 0;
    }

    extern "C" [[noreturn]] void astia_aarch64_secondary_main(u64 context_address) {
        secondary_context& context =
            *reinterpret_cast<secondary_context*>(context_address);

        astia::arch::aarch64::set_cpu_index(context.cpu_index);

        // CPACR_EL1 resets with FPEN trapping.  The boot CPU enables FP/SIMD
        // in early_boot.cpp; a secondary must do the same before its first
        // context_switch, which saves and restores the FPSIMD file, and
        // before any compiler-emitted NEON in library code.
        {
            u64 cpacr = 0;

            __asm__ volatile("mrs %0, cpacr_el1" : "=r"(cpacr));

            cpacr |= 3ull << 20;

            __asm__ volatile("msr cpacr_el1, %0" : : "r"(cpacr) : "memory");
            isb();
        }

        write_mair(context.mair);
        write_tcr(context.tcr);
        write_ttbr0(context.ttbr0);
        write_ttbr1(context.ttbr1);
        dsb_sy();
        isb();
        tlbi_vmalle1();
        dsb_sy();
        isb();

        u64 sctlr = read_sctlr();

        sctlr |= sctlr_m | sctlr_c | sctlr_i | sctlr_wxn;
        sctlr &= ~(sctlr_e0e | sctlr_ee);

        write_sctlr(sctlr);
        isb();

        write_vbar(context.vector_table);
        isb();

        gicv3::init_result gic{};
        const gicv3::error gic_error = gicv3::initialize_cpu(
            gicv3::region{context.gicr_base, context.gicr_size}, gic);

        if (result_table != nullptr && context.cpu_index < result_capacity) {
            cpu_result& result = result_table[context.cpu_index];

            result.mpidr         = read_mpidr();
            result.redistributor = gic.redistributor_base;
            result.affinity      = gic.affinity;
            result.online        = gic_error == gicv3::error::none;
        }

        if (gic_error == gicv3::error::none) {
            astia::arch::aarch64::register_cpu(context.cpu_index, gic.affinity);
            astia::arch::cpu::note_online(context.cpu_index);

            __asm__ volatile("msr daifclr, #2" : : : "memory");
            __asm__ volatile("isb" : : : "memory");
        }

        (void) astia::arch::aarch64::note_cpu_online();

#if defined(ASTIA_AARCH64_GENERIC)
        // The boot CPU publishes this CPU's scheduler state from the
        // scheduler init step; until then there is nothing to run.
        while (!astia::arch::aarch64::scheduler_ready()) {
            astia::arch::cpu::halt();
        }

        if (astia::proc::scheduler::start_cpu(context.cpu_index)) {
            while (true) {
                astia::arch::cpu::halt();

                if (astia::arch::cpu::consume_reschedule() ||
                    astia::arch::cpu::consume_should_yield())
                    astia::proc::scheduler::yield();
            }
        }
#endif

        while (true) {
            __asm__ volatile("wfe" : : : "memory");
        }
    }

    bool start(const boot_info& info, u64 boot_redistributor, cpu_result* results,
               u32 capacity, u32& online) {
        online = 1;

        if (results == nullptr || capacity < info.cpu_count)
            return false;

        for (u32 index = 0; index < info.cpu_count; ++index) {
            results[index]       = cpu_result{};
            results[index].mpidr = info.cpus[index].mpidr;
        }

        boot_affinity_value = static_cast<u32>(gicv3::affinity_from_mpidr(read_mpidr()));

        // The boot CPU is scheduler CPU 0 (TPIDR_EL1 keeps that index), so
        // IPIs from the secondaries can target it.
        astia::arch::aarch64::register_cpu(0, boot_affinity_value);

        if (info.cpu_count <= 1)
            return true;

        if (!info.psci.present)
            return false;

        astia::arch::aarch64::reset_online_cpu_count();

        secondary_total = 0;

        for (u32 index = 0; index < max_cpus; ++index) {
            ipi_received[index].store(0, memory_order::release);
        }

        const u64 boot_affinity = boot_affinity_value;
        const u64 ttbr0         = read_ttbr0();
        const u64 ttbr1         = read_ttbr1();
        const u64 tcr           = read_tcr();
        const u64 mair          = read_mair();
        const u64 vectors       = reinterpret_cast<u64>(__vector_table);

        result_table    = results;
        result_capacity = capacity;

        u32 secondary = 0;

        for (u32 index = 0; index < info.cpu_count; ++index) {
            if (gicv3::affinity_from_mpidr(info.cpus[index].mpidr) == boot_affinity) {
                results[index].online        = true;
                results[index].affinity      = static_cast<u32>(boot_affinity);
                results[index].redistributor = boot_redistributor;

                continue;
            }

            if (secondary >= max_secondaries)
                return false;

            secondary_context& context = contexts[secondary];

            context = secondary_context{};
            context.stack_top =
                reinterpret_cast<u64>(&secondary_stacks[secondary][0]) + stack_bytes;
            context.ttbr0        = ttbr0;
            context.ttbr1        = ttbr1;
            context.tcr          = tcr;
            context.mair         = mair;
            context.vector_table = vectors;
            context.gicr_base    = info.gic.redistributor_base;
            context.gicr_size    = info.gic.redistributor_size;
            context.gicd_base    = info.gic.distributor_base;
            context.gicd_size    = info.gic.distributor_size;
            context.cpu_index    = index;

            clean_data_cache(&context, sizeof context);

            const i64 status = astia::plat::aarch64_virt::psci::cpu_on(
                info.cpus[index].mpidr,
                reinterpret_cast<u64>(&astia_aarch64_secondary_entry),
                reinterpret_cast<u64>(&context));
            if (status != 0)
                return false;

            secondary_affinity[secondary_total++] =
                static_cast<u32>(gicv3::affinity_from_mpidr(info.cpus[index].mpidr));

            ++secondary;
        }

        constexpr u32 spin_limit = 200000000;
        u32           spin       = 0;

        while (astia::arch::platform::online_cpu_count() < info.cpu_count &&
               spin < spin_limit) {
            __asm__ volatile("yield" : : : "memory");
            ++spin;
        }

        online = astia::arch::platform::online_cpu_count();

        if (online != info.cpu_count)
            return false;

        for (u32 index = 0; index < info.cpu_count; ++index) {
            if (!results[index].online)
                return false;
        }

        return true;
    }
} // namespace astia::boot::aarch64::virt::smp
