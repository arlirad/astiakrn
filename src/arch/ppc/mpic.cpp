#include "mpic.hpp"

#include <astia/arch/interrupts.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

#include "cpu.hpp"
#include "exception.hpp"
#include "irq_dispatch.hpp"
#include "msr.hpp"

// Freescale MPIC (OpenPIC) programming for the e500, as QEMU's ppce500 models
// it (hw/intc/openpic.c, MPIC 4.2):
//   - per-source registers start at 0x10000, 0x20 apart: +0x00 IVPR
//     (mask/priority/sense/vector), +0x10 IDR (target CPUs), +0x18 ILR
//     (output selection on 4.2);
//   - per-CPU registers start at 0x20000: +0x80 CTPR, +0xA0 IACK, +0xB0 EOI;
//   - the global block starts at 0: +0x20 GCR and the IPI registers
//     (+0x40.. deliver an IPI, +0x10A0.. program its vector).
// INTx sources are the external inputs below 16, so the "fsl,mpic" internal
// interrupt quirks do not apply; they are ordinary level sources.
namespace astia::arch::ppc::mpic {
    namespace {
        constexpr u32 max_source = 196;

        constexpr u32 source_block  = 0x10000;
        constexpr u32 source_stride = 0x20;
        constexpr u32 ivpr_offset   = 0x00;
        constexpr u32 idr_offset    = 0x10;
        constexpr u32 ilr_offset    = 0x18;

        constexpr u32 cpu_block   = 0x20000;
        constexpr u32 ctpr_offset = 0x80;
        constexpr u32 iack_offset = 0xA0;
        constexpr u32 eoi_offset  = 0xB0;

        constexpr u32 gcr_offset    = 0x1020;
        constexpr u32 gcr_mode_mask = 0x60000000;

        // IPI block: a write to +0x40 + 0x10 * n raises IPI n on the CPUs named
        // by the written mask; +0x10A0 + 0x10 * n holds its IVPR.
        constexpr u32 ipi_deliver = 0x40;
        constexpr u32 ipi_ivpr    = 0x10A0;

        constexpr u32 ivpr_mask     = 1u << 31;
        constexpr u32 ivpr_priority = 8u << 16;
        // Linux's MPIC definitions: bit 23 is POLARITY_POSITIVE (set =
        // positive, clear = negative) and bit 22 is SENSE_LEVEL (set = level,
        // clear = edge).
        constexpr u32 ivpr_positive = 1u << 23;
        constexpr u32 ivpr_level    = 1u << 22;
        constexpr u32 vector_mask   = 0xffff;

        /// The OpenPIC interrupt specifier's second cell selects the source
        /// characteristics exactly like Linux's map_mpic_senses:
        /// 0 edge rising, 1 level active low, 2 level active high,
        /// 3 edge falling.
        u32 ivpr_trigger_bits(u32 trigger) {
            switch (trigger & 3u) {
            case 1: // level active low
                return ivpr_level;
            case 2: // level active high
                return ivpr_positive | ivpr_level;
            case 3: // edge falling
                return 0;
            default: // edge rising
                return ivpr_positive;
            }
        }

        volatile u32* registers = nullptr;

        core::spinlock controller_lock;

        struct source_route {
            u32  users = 0;
            bool used  = false;
        };

        source_route routes[max_source]{};

        /// Vector the last IACK read returned, for the delivery probe.
        volatile u32 last_ack = 0;

        volatile u32 probe_runs = 0;

        void probe_handler() {
            probe_runs = probe_runs + 1;
        }

        volatile u32& register_at(u32 offset) {
            return registers[offset / sizeof(u32)];
        }

        volatile u32& source_register(u32 source, u32 offset) {
            return register_at(source_block + source * source_stride + offset);
        }

        /// IVOR4: acknowledge the highest-priority source, run its line, then
        /// signal end of interrupt.  Book E cleared MSR[EE] on entry, so the
        /// dispatch cannot re-enter this handler.
        void external_input(exception_frame&) {
            const u32 vector = register_at(cpu_block + iack_offset) & vector_mask;

            last_ack = vector;

            if (vector < max_source) {
                if (!dispatch_irq_handler(static_cast<u8>(vector))) {
                    // Nobody consumed the line (masked or empty): keep a
                    // still-asserted level source from re-raising forever.
                    (void) set_enabled(vector, false);
                }
            }

            // EOI always follows IACK: the acknowledge set the in-service bit
            // for this vector and only EOI retires it.  Skipping EOI for an
            // unhandled source would leave that priority blocking every later
            // interrupt, and the source was masked above, so a still-asserted
            // level line cannot storm.  Masking while servicing would add
            // nothing: Book E keeps MSR[EE] clear until this handler returns,
            // so the line cannot re-enter the dispatch.
            register_at(cpu_block + eoi_offset) = 0;
        }
    } // namespace

    bool install(u64 effective_base) {
        if (registers != nullptr || effective_base == 0 || (effective_base & 0xfffu) != 0)
            return false;

        registers = reinterpret_cast<volatile u32*>(static_cast<usz>(effective_base));

        // The handler reads IACK itself, so keep the controller out of proxy
        // mode: there the CPU would acknowledge on delivery (into EPR) and
        // the IACK read would return the spurious vector.
        register_at(gcr_offset) &= ~gcr_mode_mask;

        // Accept every priority; the sources set their own.
        register_at(cpu_block + ctpr_offset) = 0;

        set_handler(static_cast<u32>(exception_number::external_input), external_input);

        return true;
    }

    bool route(u32 source, u32 trigger) {
        if (registers == nullptr || source >= max_source)
            return false;

        astia::arch::interrupt_spinlock_guard guard(controller_lock);

        source_route& entry = routes[source];

        if (entry.used) {
            ++entry.users;

            return true;
        }

        // Program the source but keep it masked: the line's listeners are
        // linked after this returns, and unmask_irq_handler opens it.
        source_register(source, ivpr_offset) =
            ivpr_mask | ivpr_priority | ivpr_trigger_bits(trigger) | source;
        source_register(source, idr_offset) = 1; // CPU0 only.
        source_register(source, ilr_offset) = 0; // ordinary INT output.

        entry = {1, true};

        return true;
    }

    bool release(u32 source, u32& remaining) {
        remaining = 0;

        if (registers == nullptr || source >= max_source)
            return false;

        astia::arch::interrupt_spinlock_guard guard(controller_lock);

        source_route& entry = routes[source];

        if (!entry.used)
            return true;

        if (entry.users != 0)
            --entry.users;

        remaining = entry.users;
        if (remaining == 0) {
            source_register(source, ivpr_offset) |= ivpr_mask;
            entry = {};
        }

        return true;
    }

    bool set_enabled(u32 source, bool enabled) {
        if (registers == nullptr || source >= max_source)
            return false;

        astia::arch::interrupt_spinlock_guard guard(controller_lock);

        if (!routes[source].used)
            return false;

        u32 value = source_register(source, ivpr_offset);

        value = enabled ? (value & ~ivpr_mask) : (value | ivpr_mask);
        source_register(source, ivpr_offset) = value;

        return true;
    }

    bool read_source(u32 source, source_state& state) {
        state = {};

        if (registers == nullptr || source >= max_source)
            return false;

        astia::arch::interrupt_spinlock_guard guard(controller_lock);

        state.ivpr = source_register(source, ivpr_offset);
        state.idr  = source_register(source, idr_offset);
        state.ilr  = source_register(source, ilr_offset);

        return true;
    }

    bool probe_delivery(delivery_probe& result) {
        result = {};

        if (registers == nullptr)
            return false;

        // An unused line well inside the IRQ layer's line table and the
        // MPIC's external source range.
        constexpr u32 probe_line = 50;

        if (!route(probe_line, 1))
            return false;

        const auto cleanup = [&] {
            register_at(ipi_ivpr) = ivpr_mask;

            (void) set_enabled(probe_line, false);
            (void) astia::arch::unregister_irq_handler(probe_line);

            u32 remaining = 0;

            (void) release(probe_line, remaining);
        };

        if (!astia::arch::register_irq_handler(probe_line, probe_handler)) {
            cleanup();

            return false;
        }

        if (!set_enabled(probe_line, true) || !read_source(probe_line, result.enabled)) {
            cleanup();

            return false;
        }

        if (!set_enabled(probe_line, false) || !read_source(probe_line, result.masked)) {
            cleanup();

            return false;
        }

        if (!set_enabled(probe_line, true)) {
            cleanup();

            return false;
        }

        if (!read_source(probe_line, result.source)) {
            cleanup();

            return false;
        }

        result.gcr  = register_at(gcr_offset);
        result.ctpr = register_at(cpu_block + ctpr_offset);

        // Raise a software IPI on this CPU whose vector names the probe line:
        // the IVOR4 handler must read that vector from IACK, dispatch the
        // line, and clear it with EOI.
        register_at(ipi_ivpr) = ivpr_priority | probe_line;

        probe_runs = 0;

        const u32 saved_msr = read_msr();

        write_msr(saved_msr | msr_external_interrupt);

        register_at(ipi_deliver) = 1; // CPU0

        for (u32 spin = 0; spin < 100000 && probe_runs == 0; ++spin) {
            asm volatile("" ::: "memory");
        }

        write_msr(saved_msr);

        result.ack       = last_ack;
        result.delivered = probe_runs != 0;

        // After EOI nothing is in service, so IACK returns the spurious
        // vector (SPVE, initialised to all ones in the vector width).
        result.spurious = register_at(cpu_block + iack_offset) & vector_mask;

        cleanup();

        return result.delivered && result.ack == probe_line &&
               result.spurious == vector_mask;
    }
} // namespace astia::arch::ppc::mpic
