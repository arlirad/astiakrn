#include "mpic.hpp"

#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

#include "exception.hpp"
#include "irq_dispatch.hpp"

// Freescale MPIC (OpenPIC) programming for the e500, as QEMU's ppce500 models
// it (hw/intc/openpic.c, MPIC 4.2):
//   - per-source registers start at 0x10000, 0x20 apart: +0x00 IVPR
//     (mask/priority/sense/vector), +0x10 IDR (target CPUs), +0x18 ILR
//     (output selection on 4.2);
//   - per-CPU registers start at 0x20000: +0x80 CTPR, +0xA0 IACK, +0xB0 EOI.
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

        constexpr u32 ivpr_mask     = 1u << 31;
        constexpr u32 ivpr_priority = 8u << 16;
        constexpr u32 ivpr_polarity = 1u << 23; // PCI INTx is active low.
        constexpr u32 ivpr_sense    = 1u << 22; // and level triggered.
        constexpr u32 vector_mask   = 0xffff;

        volatile u32* registers = nullptr;

        core::spinlock controller_lock;

        struct source_route {
            u32  users = 0;
            bool used  = false;
        };

        source_route routes[max_source]{};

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
            if (vector < max_source)
                (void) dispatch_irq_handler(static_cast<u8>(vector));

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

    bool route(u32 source) {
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
            ivpr_mask | ivpr_priority | ivpr_polarity | ivpr_sense | source;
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
} // namespace astia::arch::ppc::mpic
