#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>
#include <astia/common.hpp>

namespace astia::arch {
    namespace {
        constexpr u32 signal_context_alt_stack = 1u << 0;
        constexpr u32 signal_context_fault     = 1u << 1;

        constexpr u32 usr_mode = 0x10;

        user_fault_handler        user_fault_hook        = nullptr;
        user_fault_signal_handler user_fault_signal_hook = nullptr;
    } // namespace

    static_assert(sizeof(astia_armv7_signal_context_t) <= max_signal_context_bytes);
    static_assert(sizeof(astia_armv7_syscall_image_t) == syscall_return::bytes);

    usz signal_context_bytes() {
        return sizeof(astia_armv7_signal_context_t);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<astia_armv7_signal_context_t*>(storage);

        out            = astia_armv7_signal_context_t{};
        out.image.mode = 0; // ordinary

        for (u32 index = 0; index < 7; ++index) {
            out.image.r[index] = image.raw_.r[index];
        }

        out.image.r[0] = static_cast<u32>(result);
        out.image.pc   = image.raw_.pc;
        out.image.cpsr = image.raw_.cpsr;
        out.image.sp   = image.raw_.sp;

        for (u32 index = 0; index < 7; ++index) {
            out.image.callee[index] = image.raw_.callee[index];
        }

        out.image.fp = image.raw_.fp;
        out.image.lr = image.raw_.lr;
        out.blocked  = blocked;
        out.flags    = alt_stack ? signal_context_alt_stack : 0;
        out.fault_pc = 0;
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<astia_armv7_signal_context_t*>(storage);

        out            = astia_armv7_signal_context_t{};
        out.image.mode = 0; // ordinary

        for (u32 index = 0; index < 7; ++index) {
            out.image.r[index] = frame.r[index];
        }

        out.image.pc   = frame.pc;
        out.image.cpsr = frame.cpsr;
        // The entry stub does not capture the banked user stack pointer yet.
        out.image.sp = 0;

        for (u32 index = 0; index < 7; ++index) {
            out.image.callee[index] = frame.r[4 + index];
        }

        out.image.fp = frame.r[11];
        out.image.lr = frame.lr;

        out.blocked  = blocked;
        out.flags    = (alt_stack ? signal_context_alt_stack : 0) | signal_context_fault;
        out.fault_pc = frame.pc;
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& image = *static_cast<const astia_armv7_signal_context_t*>(storage);

        if (image.image.mode > 2 || image.image.pc == 0 ||
            (image.image.cpsr & 0x1fu) != usr_mode)
            return state;

        state.valid     = true;
        state.faults    = (image.flags & signal_context_fault) != 0;
        state.blocked   = image.blocked;
        state.alt_stack = (image.flags & signal_context_alt_stack) != 0;

        return state;
    }

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        // The exception frame carries no user stack pointer yet; the banked
        // r13_usr is still live in the hardware.
        (void) frame;

        return 0;
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        (void) stack;
        (void) restorer;

        if (frame == nullptr)
            return;

        frame->r[0] = static_cast<u32>(signo);
        frame->r[1] = static_cast<u32>(info);
        frame->r[2] = static_cast<u32>(context);

        for (u32 index = 3; index < 7; ++index) {
            frame->r[index] = 0;
        }

        frame->pc = static_cast<u32>(handler);
    }

    bool register_user_fault_handler(user_fault_handler handler) {
        if (user_fault_hook != nullptr && user_fault_hook != handler)
            return false;

        user_fault_hook = handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        if (user_fault_signal_hook != nullptr && user_fault_signal_hook != handler)
            return false;

        user_fault_signal_hook = handler;

        return true;
    }
} // namespace astia::arch
