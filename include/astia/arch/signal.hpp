#pragma once

#include <astia/arch/signal_context.h>
#include <astia/common.hpp>

#include <concepts>

// A port declares the bytes its entry ABI needs below the saved context in
// <astia/arch/signal_context.h>; register-passing ports only need the
// restorer address slot.
#ifndef ASTIA_SIGNAL_FRAME_RESERVE
#define ASTIA_SIGNAL_FRAME_RESERVE 8
#endif

// A restorer entered from the handler's return address finds the saved
// context at a fixed offset above its stack pointer: the slot below it holds
// the restorer address, the context starts after the port's reserve.  Ports
// whose restorer ABI is stack-based declare the offset; sigreturn falls back
// to that slot when the context argument it was handed is unusable (a
// caller-saved register forwarded by a trampoline may not survive the
// handler).  0 disables the fallback.
#ifndef ASTIA_SIGNAL_CONTEXT_STACK_OFFSET
#define ASTIA_SIGNAL_CONTEXT_STACK_OFFSET 0
#endif

namespace astia::arch {
    class syscall_return;
    struct interrupt_frame;

    /// Upper bound on a port's saved signal-context ABI.  Generic code keeps
    /// an opaque buffer of this size; a port asserts its own struct fits, so
    /// no generic translation unit ever needs the concrete type or its size.
    /// x86_64 is the largest port: 160 bytes of GPRs plus a 512-byte FXSAVE
    /// image.  ARMv7's eager VFP/NEON file brings its image to 352 bytes.
    inline constexpr usz max_signal_context_bytes = 1024;

    /// Bytes the generic delivery reserves below the saved context for the
    /// restorer address and any handler argument slots the port's entry ABI
    /// takes on the stack (i686 cdecl: restorer, signo, info, context).
    inline constexpr usz signal_frame_reserve = ASTIA_SIGNAL_FRAME_RESERVE;

    /// Offset from the restorer's stack pointer to the saved context, or 0
    /// when the port's restorer ABI does not place it on the stack.
    inline constexpr u64 signal_context_stack_offset = ASTIA_SIGNAL_CONTEXT_STACK_OFFSET;

    /// Exact size of the port's user signal-context ABI.
    usz signal_context_bytes();

    /// Result of validating an opaque saved context copied from user memory.
    struct signal_restore_state {
        bool valid     = false;
        bool faults    = false;
        u32  blocked   = 0;
        bool alt_stack = false;
    };

    /// Encode the interrupted syscall exit into `storage`.
    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack);

    /// Encode a faulting ring-3 context into `storage`.
    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack);

    /// Validate an opaque context and report what restoring it implies.
    signal_restore_state validate_signal_context(const void* storage);

    /// The port contract: these operations exist for the selected port.
    struct signal_context_port_tag {};

    template <typename = signal_context_port_tag>
    concept signal_context_port =
        requires(void* storage, const void* const_storage, syscall_return& image,
                 i64 result, u32 blocked, bool alt) {
            { signal_context_bytes() } -> std::convertible_to<usz>;
            { capture_signal_context(storage, image, result, blocked, alt) };
            {
                validate_signal_context(const_storage)
            } -> std::same_as<signal_restore_state>;
        };
    static_assert(signal_context_port<>);
} // namespace astia::arch
