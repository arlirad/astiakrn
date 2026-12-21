#include "intc.hpp"

#include "board.hpp"

namespace astia::plat::sparc_sun4m::intc {
    namespace {
        volatile u32* register_at(u32 base, u32 offset) {
            return reinterpret_cast<volatile u32*>(static_cast<usz>(base + offset));
        }

        /// Slavio source to CPU interrupt level, from QEMU
        /// hw/intc/slavio_intctl.c (the hardware's fixed routing).
        constexpr u8 source_level[32] = {
            2, 3,  5, 7,  9, 11, 13, 2, 3, 5, 7, 9,  11, 13, 12, 12,
            6, 13, 4, 10, 8, 9,  11, 0, 0, 0, 0, 15, 15, 15, 15, 0,
        };

        static_assert(source_level[lance_irq_source] == lance_irq_level,
                      "Lance source level must match the board description");
        static_assert(source_level[timer_irq_bit] == timer_pil,
                      "timer source level must match the board description");

        struct source_slot {
            source_handler handler = nullptr;
            void*          context = nullptr;
        };

        source_slot sources[32];
    } // namespace

    u32 pending(u32 master_base) {
        return *register_at(master_base, pending_offset);
    }

    u32 disabled(u32 master_base) {
        return *register_at(master_base, disabled_offset);
    }

    void enable(u32 master_base, u32 source) {
        *register_at(master_base, enable_offset) = source;
    }

    void disable(u32 master_base, u32 source) {
        *register_at(master_base, disable_offset) = source;
    }

    void set_target_cpu(u32 master_base, u32 cpu) {
        *register_at(master_base, target_offset) = cpu;
    }

    u32 cpu_pending(u32 cpu_base) {
        return *register_at(cpu_base, pending_offset);
    }

    bool register_source(u32 source, source_handler handler, void* context) {
        if (source >= 32 || handler == nullptr || sources[source].handler != nullptr)
            return false;

        sources[source] = {handler, context};

        return true;
    }

    void unregister_source(u32 source) {
        if (source < 32)
            sources[source] = {};
    }

    bool dispatch_level(u32 level) {
        const u32 pending = *register_at(interrupt_master_base, pending_offset) &
                            ~*register_at(interrupt_master_base, disabled_offset);

        bool ran = false;

        for (u32 source = 0; source < 32; ++source) {
            if ((pending & (1u << source)) == 0 || source_level[source] != level)
                continue;

            if (sources[source].handler != nullptr) {
                sources[source].handler(sources[source].context);

                ran = true;
            }
        }

        return ran;
    }
} // namespace astia::plat::sparc_sun4m::intc
