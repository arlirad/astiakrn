#include "board.hpp"
#include "sun4i_ccu.hpp"

namespace astia::plat::sun4i::ccu {
    namespace {
        volatile u32* register_at(u32 offset) {
            return reinterpret_cast<volatile u32*>(ccu_base + offset);
        }
    } // namespace

    void enable_apb1(u32 bits) {
        *register_at(apb1_gate) |= bits;
    }

    void enable_uart0() {
        enable_apb1(apb1_uart0);
    }
} // namespace astia::plat::sun4i::ccu
