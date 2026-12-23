// SPARC64 signal-context ABI.
//
// The saved frame is the port's syscall return image plus the blocked mask
// and the faulting PC.  It mirrors astia_sparc64_signal_context_t from the
// public C header, and the static asserts keep both sides in step.

#include <astia/arch/context.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>

namespace astia::arch {
    namespace {
        /// The versioned FP extension appended after the frozen base frame.
        /// regs[] must stay 8-byte aligned: the assembly moves it as
        /// doubleword registers.
        struct signal_fp {
            u64 regs[32];
            u64 fsr;
            u32 fprs;
            u32 version;
            u32 reserved;
        };

        struct signal_context {
            u64       mode;
            u64       o0, o1, o2, o3, o4, o5;
            u64       tpc, tnpc, tstate;
            u64       sp;
            u64       o7;
            u64       l0, l1, l2, l3, l4, l5, l6, l7;
            u64       i6, i7;
            u64       i0, i1, i2, i3, i4, i5;
            u64       blocked;
            u64       flags;
            u64       fault_tpc;
            signal_fp fp;
        };

        extern "C" void astia_sparc64_capture_signal_fp(signal_fp* storage);

        static_assert(__builtin_offsetof(signal_context, fp) ==
                      sizeof(astia_sparc64_signal_context_t));
        static_assert(sizeof(signal_context) ==
                      sizeof(astia_sparc64_signal_context_v2_t));
        static_assert(sizeof(signal_context) <= max_signal_context_bytes);

#define ASTIA_SPARC64_SIGNAL_FIELD(field)                      \
    static_assert(__builtin_offsetof(signal_context, field) == \
                  __builtin_offsetof(astia_sparc64_signal_context_t, field))

        ASTIA_SPARC64_SIGNAL_FIELD(mode);
        ASTIA_SPARC64_SIGNAL_FIELD(o0);
        ASTIA_SPARC64_SIGNAL_FIELD(o1);
        ASTIA_SPARC64_SIGNAL_FIELD(o2);
        ASTIA_SPARC64_SIGNAL_FIELD(o3);
        ASTIA_SPARC64_SIGNAL_FIELD(o4);
        ASTIA_SPARC64_SIGNAL_FIELD(o5);
        ASTIA_SPARC64_SIGNAL_FIELD(tpc);
        ASTIA_SPARC64_SIGNAL_FIELD(tnpc);
        ASTIA_SPARC64_SIGNAL_FIELD(tstate);
        ASTIA_SPARC64_SIGNAL_FIELD(sp);
        ASTIA_SPARC64_SIGNAL_FIELD(o7);
        ASTIA_SPARC64_SIGNAL_FIELD(l0);
        ASTIA_SPARC64_SIGNAL_FIELD(l1);
        ASTIA_SPARC64_SIGNAL_FIELD(l2);
        ASTIA_SPARC64_SIGNAL_FIELD(l3);
        ASTIA_SPARC64_SIGNAL_FIELD(l4);
        ASTIA_SPARC64_SIGNAL_FIELD(l5);
        ASTIA_SPARC64_SIGNAL_FIELD(l6);
        ASTIA_SPARC64_SIGNAL_FIELD(l7);
        ASTIA_SPARC64_SIGNAL_FIELD(i6);
        ASTIA_SPARC64_SIGNAL_FIELD(i7);
        ASTIA_SPARC64_SIGNAL_FIELD(i0);
        ASTIA_SPARC64_SIGNAL_FIELD(i1);
        ASTIA_SPARC64_SIGNAL_FIELD(i2);
        ASTIA_SPARC64_SIGNAL_FIELD(i3);
        ASTIA_SPARC64_SIGNAL_FIELD(i4);
        ASTIA_SPARC64_SIGNAL_FIELD(i5);
        ASTIA_SPARC64_SIGNAL_FIELD(blocked);
        ASTIA_SPARC64_SIGNAL_FIELD(flags);
        ASTIA_SPARC64_SIGNAL_FIELD(fault_tpc);

        // The FP tail is the versioned extension: version is the header's
        // validity word and regs[] starts 8-byte aligned for the assembly.
        static_assert(__builtin_offsetof(signal_context, fp) ==
                      __builtin_offsetof(astia_sparc64_signal_context_v2_t, fp));
        static_assert(__builtin_offsetof(signal_fp, regs) ==
                      __builtin_offsetof(astia_sparc64_signal_fp_t, regs));
        static_assert(__builtin_offsetof(signal_fp, fsr) ==
                      __builtin_offsetof(astia_sparc64_signal_fp_t, fsr));
        static_assert(__builtin_offsetof(signal_fp, fprs) ==
                      __builtin_offsetof(astia_sparc64_signal_fp_t, fprs));
        static_assert(__builtin_offsetof(signal_fp, version) ==
                      __builtin_offsetof(astia_sparc64_signal_fp_t, version));

#undef ASTIA_SPARC64_SIGNAL_FIELD

        constexpr u64 signal_context_alt_stack = 1;
    } // namespace

    usz signal_context_bytes() {
        return sizeof(signal_context);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& saved = *static_cast<signal_context*>(storage);

        saved      = signal_context{};
        saved.mode = static_cast<u64>(return_mode::ordinary);
        saved.o0   = static_cast<u64>(result);

        saved.tpc     = 0;
        saved.tnpc    = 0;
        saved.tstate  = 0;
        saved.sp      = image.stack_pointer();
        saved.blocked = blocked;
        saved.flags   = alt_stack ? signal_context_alt_stack : 0;

        // The handler runs on the same FP file, so the interrupted image
        // must ride with the context or handler FP writes clobber it.
        astia_sparc64_capture_signal_fp(&saved.fp);
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        (void) frame;

        if (storage == nullptr)
            return;

        auto& saved = *static_cast<signal_context*>(storage);

        saved         = signal_context{};
        saved.blocked = blocked;
        saved.flags   = alt_stack ? signal_context_alt_stack : 0;

        astia_sparc64_capture_signal_fp(&saved.fp);
    }

    u64 interrupt_stack_pointer(const interrupt_frame*) {
        return 0;
    }

    void interrupt_enter_signal(interrupt_frame*, u64, u64, u64, u64, u64, u64) {
        // Ring-3 signal entry is not implemented on SPARC64 yet.
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& saved = *static_cast<const signal_context*>(storage);

        state.valid     = saved.mode <= static_cast<u64>(return_mode::sigreturn);
        state.faults    = false;
        state.blocked   = static_cast<u32>(saved.blocked);
        state.alt_stack = (saved.flags & signal_context_alt_stack) != 0;

        return state;
    }
} // namespace astia::arch
