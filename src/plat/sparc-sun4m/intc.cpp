#include "intc.hpp"

namespace astia::plat::sparc_sun4m::intc {
    namespace {
        volatile u32* register_at(u32 base, u32 offset) {
            return reinterpret_cast<volatile u32*>(static_cast<usz>(base + offset));
        }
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
} // namespace astia::plat::sparc_sun4m::intc
