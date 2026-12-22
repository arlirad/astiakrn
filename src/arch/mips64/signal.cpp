// MIPS64 signal-context ABI.
//
// The saved context is the n64 syscall image followed by the signal
// bookkeeping sigreturn validates.  User mode is not entered yet, so these
// paths are link-complete but only exercised once user entry lands.
#include <astia/arch/context.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/user_layout.hpp>

#include "context.hpp"

#include <cstddef>

// restore_signal() reinterprets the saved signal context as the n64 syscall
// image, so the first 26 words of astia_mips64_signal_context_t must match
// the syscall_return layout field for field; the bookkeeping words follow.
static_assert(sizeof(astia_mips64_signal_context_t) == 62 * sizeof(astia::u64));
static_assert(offsetof(astia_mips64_signal_context_t, mode) == 0);
static_assert(offsetof(astia_mips64_signal_context_t, v0) == 8);
static_assert(offsetof(astia_mips64_signal_context_t, a0) == 24);
static_assert(offsetof(astia_mips64_signal_context_t, arg4) == 56);
static_assert(offsetof(astia_mips64_signal_context_t, epc) == 72);
static_assert(offsetof(astia_mips64_signal_context_t, status) == 80);
static_assert(offsetof(astia_mips64_signal_context_t, sp) == 88);
static_assert(offsetof(astia_mips64_signal_context_t, callee) == 96);
static_assert(offsetof(astia_mips64_signal_context_t, fp) == 160);
static_assert(offsetof(astia_mips64_signal_context_t, ra) == 168);
static_assert(offsetof(astia_mips64_signal_context_t, hi) == 176);
static_assert(offsetof(astia_mips64_signal_context_t, lo) == 184);
static_assert(offsetof(astia_mips64_signal_context_t, userlocal) == 192);
static_assert(offsetof(astia_mips64_signal_context_t, t9) == 200);
static_assert(offsetof(astia_mips64_signal_context_t, blocked) == 208);
static_assert(offsetof(astia_mips64_signal_context_t, flags) == 216);
static_assert(offsetof(astia_mips64_signal_context_t, fault_epc) == 224);
static_assert(offsetof(astia_mips64_signal_context_t, f) == 232);
static_assert(offsetof(astia_mips64_signal_context_t, fcsr) == 488);

namespace {
    /* The mips64 signal tail carries the user CP1 register file.  The kernel
     * is soft-float, so CU1 is opened only around the transfers and the
     * previous Status is restored immediately. */
    void save_fp_tail(astia_mips64_signal_context_t& out) {
        if (astia::arch::astia_mips64_fpu_present == 0)
            return;

        astia::u64 status = 0;

        __asm__ volatile("mfc0 %0, $12" : "=r"(status));

        const astia::u64 enabled = status | 0x20000000ull;

        __asm__ volatile("mtc0 %0, $12" : : "r"(enabled) : "memory");
        __asm__ volatile("ehb");
        __asm__ volatile(".set push\n\t"
                         ".set hardfloat\n\t"
                         ".set fp=64\n\t"
                         "sdc1 $f0, 0(%0)\n\t"
                         "sdc1 $f1, 8(%0)\n\t"
                         "sdc1 $f2, 16(%0)\n\t"
                         "sdc1 $f3, 24(%0)\n\t"
                         "sdc1 $f4, 32(%0)\n\t"
                         "sdc1 $f5, 40(%0)\n\t"
                         "sdc1 $f6, 48(%0)\n\t"
                         "sdc1 $f7, 56(%0)\n\t"
                         "sdc1 $f8, 64(%0)\n\t"
                         "sdc1 $f9, 72(%0)\n\t"
                         "sdc1 $f10, 80(%0)\n\t"
                         "sdc1 $f11, 88(%0)\n\t"
                         "sdc1 $f12, 96(%0)\n\t"
                         "sdc1 $f13, 104(%0)\n\t"
                         "sdc1 $f14, 112(%0)\n\t"
                         "sdc1 $f15, 120(%0)\n\t"
                         "sdc1 $f16, 128(%0)\n\t"
                         "sdc1 $f17, 136(%0)\n\t"
                         "sdc1 $f18, 144(%0)\n\t"
                         "sdc1 $f19, 152(%0)\n\t"
                         "sdc1 $f20, 160(%0)\n\t"
                         "sdc1 $f21, 168(%0)\n\t"
                         "sdc1 $f22, 176(%0)\n\t"
                         "sdc1 $f23, 184(%0)\n\t"
                         "sdc1 $f24, 192(%0)\n\t"
                         "sdc1 $f25, 200(%0)\n\t"
                         "sdc1 $f26, 208(%0)\n\t"
                         "sdc1 $f27, 216(%0)\n\t"
                         "sdc1 $f28, 224(%0)\n\t"
                         "sdc1 $f29, 232(%0)\n\t"
                         "sdc1 $f30, 240(%0)\n\t"
                         "sdc1 $f31, 248(%0)\n\t"
                         ".set pop"
                         :
                         : "r"(out.f)
                         : "memory");

        astia::u32 fcsr = 0;

        __asm__ volatile(".set push\n\t"
                         ".set hardfloat\n\t"
                         "cfc1 %0, $31\n\t"
                         ".set pop"
                         : "=r"(fcsr));

        out.fcsr = fcsr;

        __asm__ volatile("mtc0 %0, $12" : : "r"(status) : "memory");
        __asm__ volatile("ehb");
    }

    void restore_fp_tail(const astia_mips64_signal_context_t& in) {
        if (astia::arch::astia_mips64_fpu_present == 0)
            return;

        astia::u64 status = 0;

        __asm__ volatile("mfc0 %0, $12" : "=r"(status));

        const astia::u64 enabled = status | 0x20000000ull;

        __asm__ volatile("mtc0 %0, $12" : : "r"(enabled) : "memory");
        __asm__ volatile("ehb");
        __asm__ volatile(".set push\n\t"
                         ".set hardfloat\n\t"
                         ".set fp=64\n\t"
                         "ldc1 $f0, 0(%0)\n\t"
                         "ldc1 $f1, 8(%0)\n\t"
                         "ldc1 $f2, 16(%0)\n\t"
                         "ldc1 $f3, 24(%0)\n\t"
                         "ldc1 $f4, 32(%0)\n\t"
                         "ldc1 $f5, 40(%0)\n\t"
                         "ldc1 $f6, 48(%0)\n\t"
                         "ldc1 $f7, 56(%0)\n\t"
                         "ldc1 $f8, 64(%0)\n\t"
                         "ldc1 $f9, 72(%0)\n\t"
                         "ldc1 $f10, 80(%0)\n\t"
                         "ldc1 $f11, 88(%0)\n\t"
                         "ldc1 $f12, 96(%0)\n\t"
                         "ldc1 $f13, 104(%0)\n\t"
                         "ldc1 $f14, 112(%0)\n\t"
                         "ldc1 $f15, 120(%0)\n\t"
                         "ldc1 $f16, 128(%0)\n\t"
                         "ldc1 $f17, 136(%0)\n\t"
                         "ldc1 $f18, 144(%0)\n\t"
                         "ldc1 $f19, 152(%0)\n\t"
                         "ldc1 $f20, 160(%0)\n\t"
                         "ldc1 $f21, 168(%0)\n\t"
                         "ldc1 $f22, 176(%0)\n\t"
                         "ldc1 $f23, 184(%0)\n\t"
                         "ldc1 $f24, 192(%0)\n\t"
                         "ldc1 $f25, 200(%0)\n\t"
                         "ldc1 $f26, 208(%0)\n\t"
                         "ldc1 $f27, 216(%0)\n\t"
                         "ldc1 $f28, 224(%0)\n\t"
                         "ldc1 $f29, 232(%0)\n\t"
                         "ldc1 $f30, 240(%0)\n\t"
                         "ldc1 $f31, 248(%0)\n\t"
                         ".set pop"
                         :
                         : "r"(in.f)
                         : "memory");

        const astia::u32 fcsr = static_cast<astia::u32>(in.fcsr);

        __asm__ volatile(".set push\n\t"
                         ".set hardfloat\n\t"
                         "ctc1 %0, $31\n\t"
                         ".set pop"
                         :
                         : "r"(fcsr));

        __asm__ volatile("mtc0 %0, $12" : : "r"(status) : "memory");
        __asm__ volatile("ehb");
    }
} // namespace

namespace astia::arch {
    namespace {
        constexpr u64 signal_context_alt_stack = 1u << 0;
        constexpr u64 signal_context_fault     = 1u << 1;
    } // namespace

    usz signal_context_bytes() {
        return sizeof(astia_mips64_signal_context_t);
    }

    user_context caller_image(const syscall_return& image, u64 a0, u64 a1, u64 a2, u64 a3,
                              u64 a4, u64 a5, u64 fs_base) {
        user_context result;

        auto* words = static_cast<u64*>(result.data());

        const auto& raw = image.raw_;

        words[0]  = raw.mode;
        words[1]  = raw.v0;
        words[2]  = raw.v1;
        words[3]  = a0;
        words[4]  = a1;
        words[5]  = a2;
        words[6]  = a3;
        words[7]  = a4;
        words[8]  = a5;
        words[9]  = raw.epc;
        words[10] = raw.status;
        words[11] = raw.sp;

        for (u32 index = 0; index < 8; ++index) {
            words[12 + index] = raw.callee[index];
        }

        words[20] = raw.fp;
        words[21] = raw.ra;
        words[22] = raw.hi;
        words[23] = raw.lo;
        words[24] = fs_base;
        words[25] = raw.t9;

        return result;
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<astia_mips64_signal_context_t*>(storage);

        const auto& raw = image.raw_;

        out        = astia_mips64_signal_context_t{};
        out.mode   = raw.mode;
        out.v0     = static_cast<u64>(result);
        out.v1     = raw.v1;
        out.a0     = raw.a0;
        out.a1     = raw.a1;
        out.a2     = raw.a2;
        out.a3     = raw.a3;
        out.arg4   = raw.arg4;
        out.arg5   = raw.arg5;
        out.epc    = raw.epc;
        out.status = raw.status;
        out.sp     = raw.sp;

        for (u32 index = 0; index < 8; ++index) {
            out.callee[index] = raw.callee[index];
        }

        out.fp        = raw.fp;
        out.ra        = raw.ra;
        out.hi        = raw.hi;
        out.lo        = raw.lo;
        out.userlocal = raw.userlocal;
        out.t9        = raw.t9;
        out.blocked   = blocked;
        out.flags     = alt_stack ? signal_context_alt_stack : 0;
        out.fault_epc = 0;

        save_fp_tail(out);
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<astia_mips64_signal_context_t*>(storage);

        out           = astia_mips64_signal_context_t{};
        out.mode      = static_cast<u64>(return_mode::ordinary);
        out.v0        = frame.v0;
        out.v1        = frame.v1;
        out.a0        = frame.a0;
        out.a1        = frame.a1;
        out.a2        = frame.a2;
        out.a3        = frame.a3;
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
        out.t9        = frame.t9;
        out.blocked   = blocked;
        out.flags     = (alt_stack ? signal_context_alt_stack : 0) | signal_context_fault;
        out.fault_epc = frame.epc;

        __asm__ volatile("mfc0 %0, $4, 2" : "=r"(out.userlocal));

        save_fp_tail(out);
    }

    // Syscall entry/exit mapping between the n64 register frame and the
    // return image.  The image layout is the one in syscall_image.hpp.
    void syscall_entry_capture(syscall_return& image, const u64* args, u64 epc,
                               u64 status, u64 sp, const u64* callee, u64 fp, u64 lr,
                               u64 t9, u64 userlocal) {
        auto& raw = image.raw_;

        raw = {};

        raw.mode      = static_cast<u64>(return_mode::ordinary);
        raw.a0        = args[0];
        raw.a1        = args[1];
        raw.a2        = args[2];
        raw.a3        = args[3];
        raw.arg4      = args[4];
        raw.arg5      = args[5];
        raw.epc       = epc;
        raw.status    = status;
        raw.sp        = sp;
        raw.t9        = t9;
        raw.userlocal = userlocal;

        for (u32 index = 0; index < 8; ++index) {
            raw.callee[index] = callee[index];
        }

        raw.fp = fp;
        raw.ra = lr;
    }

    void syscall_entry_return(syscall_return& image, u64* args, u64& epc, u64& status,
                              u64& sp, u64* callee, u64& fp, u64& lr, u64& t9,
                              u64& userlocal, i64 result) {
        const auto& raw = image.raw_;

        args[0]   = raw.a0;
        args[1]   = raw.a1;
        args[2]   = raw.a2;
        args[3]   = raw.a3;
        args[4]   = raw.arg4;
        args[5]   = raw.arg5;
        epc       = raw.epc;
        status    = raw.status;
        sp        = raw.sp;
        t9        = raw.t9;
        userlocal = raw.userlocal;

        for (u32 index = 0; index < 8; ++index) {
            callee[index] = raw.callee[index];
        }

        fp = raw.fp;
        lr = raw.ra;

        if (image.mode() == return_mode::sigreturn) {
            // These live in CP0/HI/LO, not in the GPR frame the caller writes
            // back, so restore them here.
            __asm__ volatile("mthi %0" : : "r"(raw.hi) : "memory");
            __asm__ volatile("mtlo %0" : : "r"(raw.lo) : "memory");
            __asm__ volatile("mtc0 %0, $4, 2" : : "r"(raw.userlocal) : "memory");
            __asm__ volatile("ehb");
        }

        (void) result;
    }

    extern "C" void astia_mips64_restore_signal_fp(const void* storage) {
        if (storage == nullptr)
            return;

        restore_fp_tail(*static_cast<const astia_mips64_signal_context_t*>(storage));
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& in = *static_cast<const astia_mips64_signal_context_t*>(storage);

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
