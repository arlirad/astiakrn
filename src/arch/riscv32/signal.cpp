#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>

// Minimal RISC-V 32-bit signal-context ABI.  The user signal path is a later
// milestone; this layer round-trips the opaque context through the generic
// interfaces without claiming to resume a handler yet.
namespace astia::arch {
    usz signal_context_bytes() {
        return sizeof(astia_riscv32_signal_context_t);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto* saved = static_cast<astia_riscv32_signal_context_t*>(storage);

        *saved         = astia_riscv32_signal_context_t{};
        saved->mode    = static_cast<u32>(image.mode());
        saved->a0      = static_cast<u32>(result);
        saved->sp      = static_cast<u32>(image.stack_pointer());
        saved->blocked = blocked;
        saved->flags   = alt_stack ? 1u : 0u;
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto* saved = static_cast<astia_riscv32_signal_context_t*>(storage);

        *saved            = astia_riscv32_signal_context_t{};
        saved->sepc       = frame.sepc;
        saved->sstatus    = frame.sstatus;
        saved->sp         = frame.x[2];
        saved->blocked    = blocked;
        saved->flags      = alt_stack ? 1u : 0u;
        saved->fault_sepc = frame.sepc;
    }

    signal_restore_state validate_signal_context(const void* storage) {
        (void) storage;

        return {};
    }
} // namespace astia::arch
