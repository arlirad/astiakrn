#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/user_layout.hpp>

// RISC-V 32-bit signal-context ABI.  The saved context starts with the same
// fields as syscall_return::layout, so restore_signal adopts it directly; the
// trailing fields carry the signal bookkeeping.
namespace astia::arch {
    namespace {
        constexpr u32 signal_context_alt_stack = 1u << 0;
        constexpr u32 signal_context_fault     = 1u << 1;

        /// sstatus.SPP is the privilege sret returns to: set means S-mode.
        constexpr u32 sstatus_spp = 1u << 8;
    } // namespace

    static_assert(sizeof(astia_riscv32_signal_context_t) <= max_signal_context_bytes);
    static_assert(sizeof(astia_riscv32_signal_context_t) >= syscall_return::bytes);

    usz signal_context_bytes() {
        return sizeof(astia_riscv32_signal_context_t);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto* saved = static_cast<astia_riscv32_signal_context_t*>(storage);

        *saved = astia_riscv32_signal_context_t{};

        saved->mode       = static_cast<u32>(image.mode());
        saved->a0         = static_cast<u32>(result);
        saved->a1         = image.raw_.a[1];
        saved->a2         = image.raw_.a[2];
        saved->a3         = image.raw_.a[3];
        saved->a4         = image.raw_.a[4];
        saved->a5         = image.raw_.a[5];
        saved->a6         = image.raw_.a[6];
        saved->a7         = image.raw_.a[7];
        saved->sepc       = image.raw_.sepc;
        saved->sstatus    = image.raw_.sstatus;
        saved->sp         = image.raw_.sp;
        saved->s0         = image.raw_.callee[0];
        saved->s1         = image.raw_.callee[1];
        saved->s2         = image.raw_.callee[2];
        saved->s3         = image.raw_.callee[3];
        saved->s4         = image.raw_.callee[4];
        saved->s5         = image.raw_.callee[5];
        saved->s6         = image.raw_.callee[6];
        saved->s7         = image.raw_.callee[7];
        saved->s8         = image.raw_.callee[8];
        saved->s9         = image.raw_.callee[9];
        saved->s10        = image.raw_.callee[10];
        saved->s11        = image.raw_.callee[11];
        saved->ra         = image.raw_.ra;
        saved->tp         = image.raw_.tp;
        saved->gp         = image.raw_.gp;
        saved->t0         = image.raw_.t[0];
        saved->t1         = image.raw_.t[1];
        saved->t2         = image.raw_.t[2];
        saved->t3         = image.raw_.t[3];
        saved->t4         = image.raw_.t[4];
        saved->t5         = image.raw_.t[5];
        saved->t6         = image.raw_.t[6];
        saved->blocked    = blocked;
        saved->flags      = alt_stack ? signal_context_alt_stack : 0;
        saved->fault_sepc = 0;
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto* saved = static_cast<astia_riscv32_signal_context_t*>(storage);

        *saved = astia_riscv32_signal_context_t{};

        saved->mode    = 0; // ordinary
        saved->a0      = frame.x[10];
        saved->a1      = frame.x[11];
        saved->a2      = frame.x[12];
        saved->a3      = frame.x[13];
        saved->a4      = frame.x[14];
        saved->a5      = frame.x[15];
        saved->a6      = frame.x[16];
        saved->a7      = frame.x[17];
        saved->sepc    = frame.sepc;
        saved->sstatus = frame.sstatus;
        saved->sp      = frame.x[2];
        saved->s0      = frame.x[8];
        saved->s1      = frame.x[9];
        saved->s2      = frame.x[18];
        saved->s3      = frame.x[19];
        saved->s4      = frame.x[20];
        saved->s5      = frame.x[21];
        saved->s6      = frame.x[22];
        saved->s7      = frame.x[23];
        saved->s8      = frame.x[24];
        saved->s9      = frame.x[25];
        saved->s10     = frame.x[26];
        saved->s11     = frame.x[27];
        saved->ra      = frame.x[1];
        saved->tp      = frame.x[4];
        saved->gp      = frame.x[3];
        saved->t0      = frame.x[5];
        saved->t1      = frame.x[6];
        saved->t2      = frame.x[7];
        saved->t3      = frame.x[28];
        saved->t4      = frame.x[29];
        saved->t5      = frame.x[30];
        saved->t6      = frame.x[31];
        saved->blocked = blocked;
        saved->flags = (alt_stack ? signal_context_alt_stack : 0) | signal_context_fault;
        saved->fault_sepc = frame.sepc;
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& saved = *static_cast<const astia_riscv32_signal_context_t*>(storage);

        state.valid =
            saved.sepc != 0 && saved.sepc < riscv32::user_layout_policy::address_limit &&
            saved.sp != 0 && saved.sp < riscv32::user_layout_policy::address_limit &&
            (saved.sstatus & sstatus_spp) == 0;
        state.faults =
            (saved.flags & signal_context_fault) != 0 && saved.sepc == saved.fault_sepc;
        state.blocked   = saved.blocked;
        state.alt_stack = (saved.flags & signal_context_alt_stack) != 0;

        return state;
    }
} // namespace astia::arch
