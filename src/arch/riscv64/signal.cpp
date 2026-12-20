#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/user_layout.hpp>

namespace astia::arch {
    namespace {
        using policy = riscv64::user_layout_policy;

        constexpr u64 flag_alt_stack = 1;
        constexpr u64 flag_fault     = 2;

        constexpr u64 sstatus_spp = u64{1} << 8;

        [[nodiscard]] bool user_span_ok(u64 address, u64 bytes) {
            if (bytes == 0 || address < policy::image_base ||
                address >= policy::address_limit ||
                bytes > policy::address_limit - address)
                return false;

            return policy::is_canonical(address) &&
                   policy::is_canonical(address + bytes - 1);
        }

        constexpr u32 callee_slots[12] = {8, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
        constexpr u32 temp_slots[7]    = {5, 6, 7, 28, 29, 30, 31};
    } // namespace

    usz signal_context_bytes() {
        return sizeof(astia_riscv64_signal_context_t);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto* saved = static_cast<astia_riscv64_signal_context_t*>(storage);

        *saved      = astia_riscv64_signal_context_t{};
        saved->mode = static_cast<u64>(return_mode::signal);
        saved->a[0] = static_cast<u64>(result);

        for (usz index = 1; index < 6; ++index) {
            saved->a[index] = image.raw_.a[index];
        }

        saved->sepc    = image.raw_.sepc;
        saved->sstatus = image.raw_.sstatus;
        saved->sp      = image.raw_.sp;

        for (usz index = 0; index < 12; ++index) {
            saved->callee[index] = image.raw_.callee[index];
        }

        saved->ra = image.raw_.ra;
        saved->tp = image.raw_.tp;
        saved->gp = image.raw_.gp;

        for (usz index = 0; index < 7; ++index) {
            saved->t[index] = image.raw_.t[index];
        }

        for (usz index = 0; index < user_fp_register_count; ++index) {
            saved->f[index] = image.f_[index];
        }

        saved->fcsr       = image.fcsr_;
        saved->blocked    = blocked;
        saved->flags      = alt_stack ? flag_alt_stack : 0;
        saved->fault_sepc = image.raw_.sepc;
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto* saved = static_cast<astia_riscv64_signal_context_t*>(storage);

        *saved         = astia_riscv64_signal_context_t{};
        saved->mode    = static_cast<u64>(return_mode::signal);
        saved->sepc    = frame.sepc;
        saved->sstatus = frame.sstatus;
        saved->sp      = frame.x[2];

        for (usz index = 0; index < 6; ++index) {
            saved->a[index] = frame.x[10 + index];
        }

        for (usz index = 0; index < 12; ++index) {
            saved->callee[index] = frame.x[callee_slots[index]];
        }

        saved->ra = frame.x[1];
        saved->tp = frame.x[4];
        saved->gp = frame.x[3];

        for (usz index = 0; index < 7; ++index) {
            saved->t[index] = frame.x[temp_slots[index]];
        }

        if ((frame.sstatus & sstatus_fs_mask) == sstatus_fs_dirty) {
            for (usz index = 0; index < user_fp_register_count; ++index) {
                saved->f[index] = frame.f[index];
            }

            saved->fcsr = frame.fcsr;
        }

        saved->blocked    = blocked;
        saved->flags      = (alt_stack ? flag_alt_stack : 0) | flag_fault;
        saved->fault_sepc = frame.sepc;
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto* saved = static_cast<const astia_riscv64_signal_context_t*>(storage);

        const u64 mode = saved->mode;

        if (mode != static_cast<u64>(return_mode::ordinary) &&
            mode != static_cast<u64>(return_mode::signal) &&
            mode != static_cast<u64>(return_mode::sigreturn))
            return state;

        // A resumed image returns to U-mode (SPP=0) at a user address.  The
        // context comes from the user stack, so every field is untrusted.
        if ((saved->sstatus & sstatus_spp) != 0)
            return state;

        if (!user_span_ok(saved->sepc, 1) || !user_span_ok(saved->sp, 1))
            return state;

        state.valid = true;
        state.faults =
            (saved->flags & flag_fault) != 0 && saved->sepc == saved->fault_sepc;
        state.blocked   = static_cast<u32>(saved->blocked);
        state.alt_stack = (saved->flags & flag_alt_stack) != 0;

        return state;
    }
} // namespace astia::arch
