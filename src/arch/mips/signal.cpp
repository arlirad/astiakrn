// MIPS32 signal-context ABI.
//
// The saved context is the O32 syscall image followed by the signal
// bookkeeping sigreturn validates.  M1 has no user mode, so these paths are
// link-complete but only exercised by the generic signal delivery code once
// EL0-style entry lands (M2b).
#include <astia/arch/exception_frame.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/user_layout.hpp>

namespace astia::arch {
    namespace {
        constexpr u64 signal_context_alt_stack = 1u << 0;
        constexpr u64 signal_context_fault     = 1u << 1;
    } // namespace

    usz signal_context_bytes() {
        return sizeof(mips_signal_context);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        // restore_signal() reinterprets this storage as the syscall image, so
        // the leading fields must stay offset-identical and the sigreturn
        // bookkeeping must follow the whole image.  This is the only place
        // that sees both layouts (the friend grant covers the private one).
        using image_layout = syscall_return::layout;

        static_assert(__builtin_offsetof(mips_signal_context, mode) ==
                      __builtin_offsetof(image_layout, mode));
        static_assert(__builtin_offsetof(mips_signal_context, v0) ==
                      __builtin_offsetof(image_layout, v0));
        static_assert(__builtin_offsetof(mips_signal_context, v1) ==
                      __builtin_offsetof(image_layout, v1));
        static_assert(__builtin_offsetof(mips_signal_context, a0) ==
                      __builtin_offsetof(image_layout, a0));
        static_assert(__builtin_offsetof(mips_signal_context, a1) ==
                      __builtin_offsetof(image_layout, a1));
        static_assert(__builtin_offsetof(mips_signal_context, a2) ==
                      __builtin_offsetof(image_layout, a2));
        static_assert(__builtin_offsetof(mips_signal_context, a3) ==
                      __builtin_offsetof(image_layout, a3));
        static_assert(__builtin_offsetof(mips_signal_context, arg4) ==
                      __builtin_offsetof(image_layout, arg4));
        static_assert(__builtin_offsetof(mips_signal_context, arg5) ==
                      __builtin_offsetof(image_layout, arg5));
        static_assert(__builtin_offsetof(mips_signal_context, epc) ==
                      __builtin_offsetof(image_layout, epc));
        static_assert(__builtin_offsetof(mips_signal_context, status) ==
                      __builtin_offsetof(image_layout, status));
        static_assert(__builtin_offsetof(mips_signal_context, sp) ==
                      __builtin_offsetof(image_layout, sp));
        static_assert(__builtin_offsetof(mips_signal_context, callee) ==
                      __builtin_offsetof(image_layout, callee));
        static_assert(__builtin_offsetof(mips_signal_context, fp) ==
                      __builtin_offsetof(image_layout, fp));
        static_assert(__builtin_offsetof(mips_signal_context, ra) ==
                      __builtin_offsetof(image_layout, ra));
        static_assert(__builtin_offsetof(mips_signal_context, gp) ==
                      __builtin_offsetof(image_layout, gp));
        static_assert(__builtin_offsetof(mips_signal_context, hi) ==
                      __builtin_offsetof(image_layout, hi));
        static_assert(__builtin_offsetof(mips_signal_context, lo) ==
                      __builtin_offsetof(image_layout, lo));
        static_assert(__builtin_offsetof(mips_signal_context, at) ==
                      __builtin_offsetof(image_layout, at));
        static_assert(__builtin_offsetof(mips_signal_context, t0) ==
                      __builtin_offsetof(image_layout, t0));
        static_assert(__builtin_offsetof(mips_signal_context, t1) ==
                      __builtin_offsetof(image_layout, t1));
        static_assert(__builtin_offsetof(mips_signal_context, t2) ==
                      __builtin_offsetof(image_layout, t2));
        static_assert(__builtin_offsetof(mips_signal_context, t3) ==
                      __builtin_offsetof(image_layout, t3));
        static_assert(__builtin_offsetof(mips_signal_context, t4) ==
                      __builtin_offsetof(image_layout, t4));
        static_assert(__builtin_offsetof(mips_signal_context, t5) ==
                      __builtin_offsetof(image_layout, t5));
        static_assert(__builtin_offsetof(mips_signal_context, t6) ==
                      __builtin_offsetof(image_layout, t6));
        static_assert(__builtin_offsetof(mips_signal_context, t7) ==
                      __builtin_offsetof(image_layout, t7));
        static_assert(__builtin_offsetof(mips_signal_context, t8) ==
                      __builtin_offsetof(image_layout, t8));
        static_assert(__builtin_offsetof(mips_signal_context, t9) ==
                      __builtin_offsetof(image_layout, t9));
        static_assert(__builtin_offsetof(mips_signal_context, blocked) ==
                      sizeof(image_layout));

        if (storage == nullptr)
            return;

        auto& out = *static_cast<mips_signal_context*>(storage);

        const auto& in = image.raw_;

        out      = mips_signal_context{};
        out.mode = static_cast<u64>(return_mode::ordinary);
        out.v0   = static_cast<u64>(result);
        out.v1   = image.mode() == return_mode::ordinary ? 0 : 1;
        out.a0   = in.a0;
        out.a1   = in.a1;
        out.a2   = in.a2;
        out.a3   = in.a3;
        out.arg4 = in.arg4;
        out.arg5 = in.arg5;
        // The trap's EPC points AT the syscall instruction (unlike x86,
        // where the pushed return address is already past it), and v0 holds
        // the syscall result.  Resuming there would re-execute the syscall
        // with the result as its number - io_submit returning 1 becomes
        // SYS_IO_DESTROY and tears the ring down under the caller (#951).
        // The saved context must resume after the instruction, matching the
        // x86 ports' return-address semantics.  A context captured while
        // entering a handler already holds the handler address: do not move
        // that one.
        out.epc       = in.epc + (image.mode() == return_mode::ordinary ? 4 : 0);
        out.status    = in.status;
        out.sp        = in.sp;
        out.callee[0] = in.callee[0];
        out.callee[1] = in.callee[1];
        out.callee[2] = in.callee[2];
        out.callee[3] = in.callee[3];
        out.callee[4] = in.callee[4];
        out.callee[5] = in.callee[5];
        out.callee[6] = in.callee[6];
        out.callee[7] = in.callee[7];
        out.fp        = in.fp;
        out.ra        = in.ra;
        out.gp        = in.gp;
        out.hi        = in.hi;
        out.lo        = in.lo;
        out.at        = in.at;
        out.t0        = in.t0;
        out.t1        = in.t1;
        out.t2        = in.t2;
        out.t3        = in.t3;
        out.t4        = in.t4;
        out.t5        = in.t5;
        out.t6        = in.t6;
        out.t7        = in.t7;
        out.t8        = in.t8;
        out.t9        = in.t9;
        out.blocked   = blocked;
        out.flags     = alt_stack ? signal_context_alt_stack : 0;
        out.fault_epc = 0;
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<mips_signal_context*>(storage);

        out           = mips_signal_context{};
        out.mode      = static_cast<u64>(return_mode::ordinary);
        out.v0        = 0;
        out.v1        = 0;
        out.a0        = frame.a0;
        out.a1        = frame.a1;
        out.a2        = frame.a2;
        out.a3        = frame.a3;
        out.arg4      = 0;
        out.arg5      = 0;
        out.epc       = frame.epc;
        out.status    = frame.status;
        out.sp        = frame.sp;
        out.callee[0] = frame.s0;
        out.callee[1] = frame.s1;
        out.callee[2] = frame.s2;
        out.callee[3] = frame.s3;
        out.callee[4] = frame.s4;
        out.callee[5] = frame.s5;
        out.callee[6] = frame.s6;
        out.callee[7] = frame.s7;
        out.fp        = frame.fp;
        out.ra        = frame.ra;
        out.hi        = frame.hi;
        out.lo        = frame.lo;
        out.at        = frame.at;
        out.t0        = frame.t0;
        out.t1        = frame.t1;
        out.t2        = frame.t2;
        out.t3        = frame.t3;
        out.t4        = frame.t4;
        out.t5        = frame.t5;
        out.t6        = frame.t6;
        out.t7        = frame.t7;
        out.t8        = frame.t8;
        out.t9        = frame.t9;
        out.blocked   = blocked;
        out.flags     = (alt_stack ? signal_context_alt_stack : 0) | signal_context_fault;
        out.fault_epc = frame.epc;
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& in = *static_cast<const mips_signal_context*>(storage);

        state.valid = in.epc != 0 && in.sp != 0 &&
                      in.epc < user_layout_policy::address_limit &&
                      in.sp < user_layout_policy::address_limit &&
                      user_layout_policy::is_canonical(in.epc) &&
                      user_layout_policy::is_canonical(in.sp);
        state.faults = state.valid && (in.flags & signal_context_fault) != 0 &&
                       in.epc == in.fault_epc;
        state.blocked   = static_cast<u32>(in.blocked);
        state.alt_stack = (in.flags & signal_context_alt_stack) != 0;

        return state;
    }
} // namespace astia::arch
