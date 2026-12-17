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
        struct signal_context {
            u64 mode;
            u64 o0, o1, o2, o3, o4, o5, o7;
            u64 tpc, tnpc, tstate;
            u64 sp;
            u64 l0, l1, l2, l3, l4, l5, l6, l7;
            u64 i0, i1, i2, i3, i4, i5, i6, i7;
            u64 blocked;
            u64 flags;
            u64 fault_tpc;
        };

        static_assert(sizeof(signal_context) == sizeof(astia_sparc64_signal_context_t));
        static_assert(sizeof(signal_context) <= max_signal_context_bytes);
        static_assert(__builtin_offsetof(signal_context, tpc) ==
                      __builtin_offsetof(astia_sparc64_signal_context_t, tpc));
        static_assert(__builtin_offsetof(signal_context, blocked) ==
                      __builtin_offsetof(astia_sparc64_signal_context_t, blocked));
        static_assert(__builtin_offsetof(signal_context, fault_tpc) ==
                      __builtin_offsetof(astia_sparc64_signal_context_t, fault_tpc));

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
