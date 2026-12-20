#include <astia/arch/context.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/hw/uart16550.hpp>

#include "gdt.hpp"

// 32-bit x86 cooperative context: the callee-saved registers, stack
// pointer and resume/entry instruction pointer, mirroring the x86_64 port.
// The user-mode half (TSS-backed ring-3 entry, fork image restore) is built
// out with the syscall path; the pieces needed by the kernel scheduler are
// complete here.

namespace astia::arch {
    extern "C" void context_user_iret();
    extern "C" void context_fork_iret();

    /// The asm switch in context.S uses the fixed offsets 0..20.
    struct context {
        u32 ebx = 0;
        u32 ebp = 0;
        u32 esi = 0;
        u32 edi = 0;
        u32 esp = 0;
        u32 eip = 0;

        // Ring-3 thread pointer for the process's static TLS.  On i386 the
        // user TLS register is %gs (the generic API keeps the x86_64 name).
        u32 fs_base = 0;

        // Ring-3 contexts own FP/SSE state; kernel contexts never touch x87
        // or xmm (the port compiles with -mno-sse/-mno-mmx).
        bool user = false;
        alignas(16) u8 fx[512]{};
    };

    static_assert(sizeof(context::ebx) == 4);

    extern "C" void astia_context_switch_raw(context*, const context*);

    namespace {
        /// The compact x87/MXCSR image the signal context carries.
        void capture_fp(astia_i686_signal_context_t& saved) {
            alignas(16) u8 area[512]{};

            asm volatile("fxsave %0" : "=m"(area));

            __builtin_memcpy(&saved.fp_control, area + 0, 2);
            __builtin_memcpy(&saved.fp_status, area + 2, 2);
            __builtin_memcpy(&saved.fp_tag, area + 4, 2);
            __builtin_memcpy(&saved.mxcsr, area + 24, 4);

            for (u32 i = 0; i < 8; ++i) {
                __builtin_memcpy(saved.fp_st[i], area + 32 + i * 16, 10);
            }
        }

        void restore_fp(const astia_i686_signal_context_t& saved) {
            alignas(16) u8 area[512]{};

            // The signal context is user-writable: MXCSR must be masked
            // with the CPU's own MXCSR_MASK before FXRSTOR, or a reserved
            // bit (or an unsupported FTZ/DAZ) raises #GP in ring 0.  The
            // mask comes from the live CPU, never from the user image.
            alignas(16) u8 current[512]{};

            asm volatile("fxsave %0" : "=m"(current));

            u32 mxcsr_mask = 0;

            __builtin_memcpy(&mxcsr_mask, current + 28, 4);

            if (mxcsr_mask == 0)
                mxcsr_mask = 0x0000FFBF; // architectural default

            const u32 mxcsr = saved.mxcsr & mxcsr_mask;

            __builtin_memcpy(area + 0, &saved.fp_control, 2);
            __builtin_memcpy(area + 2, &saved.fp_status, 2);
            __builtin_memcpy(area + 4, &saved.fp_tag, 2);
            __builtin_memcpy(area + 24, &mxcsr, 4);

            for (u32 i = 0; i < 8; ++i) {
                __builtin_memcpy(area + 32 + i * 16, saved.fp_st[i], 10);
            }

            asm volatile("fxrstor %0" : : "m"(area));
        }

        /// Saved image caller_image() stores in the opaque user context.
        struct saved_user_image {
            u32 eax     = 0;
            u32 ebx     = 0;
            u32 ecx     = 0;
            u32 edx     = 0;
            u32 esi     = 0;
            u32 edi     = 0;
            u32 ebp     = 0;
            u32 eip     = 0;
            u32 eflags  = 0;
            u32 esp     = 0;
            u32 fs_base = 0;
        };

        static_assert(sizeof(saved_user_image) <= max_user_context_bytes);
        static_assert(sizeof(astia_i686_signal_context_t) <= max_signal_context_bytes);

        const u32 user_code_selector = 0x23; // ring-3 code (0x20 + RPL 3)
        const u32 user_data_selector = 0x1B; // ring-3 data (0x18 + RPL 3)

        // iret runs at ring 0 and loads these EFLAGS bits straight from the
        // return image: IOPL would hand a ring-3 process the I/O bitmap and
        // cli/sti, NT would start a task switch, VM would enter VM86 and RF
        // resumes a debugged instruction.  A user-supplied signal context
        // must never restore them.
        constexpr u32 privileged_eflags =
            (3u << 12) | (1u << 14) | (1u << 16) | (1u << 17);

        /// Flags a signal handler starts with: no privileged bits, no
        /// single-step or direction flag, interrupts enabled.
        constexpr u32 handler_entry_flags(u32 saved) {
            return (saved & ~(privileged_eflags | 0x100u | 0x400u)) | 0x200u;
        }

        /// Flags a sigreturn context resumes with: the user's own state,
        /// minus the privileged bits, with interrupts enabled.
        constexpr u32 restored_user_flags(u32 saved) {
            return (saved & ~privileged_eflags) | 0x200u;
        }
    } // namespace

    void context_switch(context* old_context, const context* next_context) {
        if (old_context != nullptr && old_context->user) {
            asm volatile("fxsave %0" : "=m"(old_context->fx));
        }

        if (next_context != nullptr && next_context->user) {
            // The ring-0 entry stack (TSS esp0) is the thread's kernel stack
            // top, which the scheduler sets from the thread metadata before
            // this call.  Do not derive it from next_context->esp: a thread
            // switched out inside a syscall has a deep esp, and esp + 20
            // would leave an interrupt handler almost no room above the
            // stack guard.

            asm volatile("fxrstor %0" : : "m"(next_context->fx));

            // 32-bit protected mode: the TLS base comes from the %gs
            // descriptor (the IA32_GS_BASE MSR only applies in long mode).
            i686::gdt::set_user_tls(next_context->fs_base);
        }

        astia_context_switch_raw(old_context, next_context);
    }

    context* context_create() {
        return new context{};
    }

    void context_reset_fp(context* value) {
        // The architectural default: all exceptions masked (FCW 0x037F),
        // every x87 register empty (abridged tag 0xFF), MXCSR 0x1F80.
        alignas(16) u8 empty[512]{};

        const u16 fcw   = 0x037F;
        const u8  ftw   = 0xFF;
        const u32 mxcsr = 0x1F80;

        __builtin_memcpy(empty + 0, &fcw, 2);
        __builtin_memcpy(empty + 4, &ftw, 1);
        __builtin_memcpy(empty + 24, &mxcsr, 4);

        // The saved image gets the same default, so a later switch-in
        // restores a self-consistent context rather than a zeroed one
        // (zero FCW would leave every exception unmasked).
        if (value != nullptr) {
            for (usz i = 0; i < sizeof value->fx; ++i) {
                value->fx[i] = empty[i];
            }
        }

        asm volatile("fxrstor %0" : : "m"(empty) : "memory");
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->fs_base = static_cast<u32>(fs_base);
    }

    void context_activate_fs_base(const context* value, syscall_return&) {
        if (value == nullptr)
            return;

        // Publish the TLS base for the calling thread: the %gs descriptor in
        // 32-bit protected mode (the MSR is long-mode only).  Only a thread
        // resuming its own saved frame (execve) may write it; another
        // thread's TLS is installed when its context is switched in.
        i686::gdt::set_user_tls(value->fs_base);
    }

    u64 user_resume_flags() {
        return 0x202; // IF | reserved bit 1
    }

    usz user_context_bytes() {
        return sizeof(saved_user_image);
    }

    u64 user_context::stack_pointer() const noexcept {
        const auto* saved = reinterpret_cast<const saved_user_image*>(storage_);

        return saved->esp;
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        if (value == nullptr || stack_top < sizeof(u32))
            return false;

        // context_switch jumps to `entry`; leave the stack as if a call had
        // pushed a return address (cdecl: 4-byte slot, %esp 4 mod 8).
        value->esp = static_cast<u32>(stack_top) - sizeof(u32);
        value->eip = static_cast<u32>(entry);

        return true;
    }

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        if (value == nullptr || kernel_stack_top < 5 * sizeof(u32))
            return false;

        // iret frame for the ring-3 transition, top of stack last.
        auto* frame = reinterpret_cast<u32*>(static_cast<usz>(kernel_stack_top)) - 5;

        frame[0] = static_cast<u32>(entry);
        frame[1] = user_code_selector;
        frame[2] = static_cast<u32>(user_resume_flags());
        frame[3] = static_cast<u32>(user_stack_top);
        frame[4] = user_data_selector;

        value->esp     = reinterpret_cast<u32>(frame);
        value->eip     = reinterpret_cast<u32>(&context_user_iret);
        value->fs_base = static_cast<u32>(fs_base);
        value->user    = true;

        return true;
    }

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        if (user_stack_top < 3 * sizeof(u32))
            return false;

        // cdecl: the callee sees [esp] = argument0, [esp+4] = argument1,
        // with a null return address in the slot above.
        auto* stack = reinterpret_cast<u32*>(static_cast<usz>(user_stack_top)) - 2;

        stack[0]     = static_cast<u32>(argument0);
        stack[1]     = static_cast<u32>(argument1);
        *(stack - 1) = 0;

        return context_prepare_user(value, kernel_stack_top, reinterpret_cast<u32>(stack),
                                    entry, fs_base);
    }

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        if (value == nullptr || image == nullptr ||
            kernel_stack_top < 5 * sizeof(u32) + 8 * sizeof(u32))
            return false;

        const auto& saved = *reinterpret_cast<const saved_user_image*>(image->data());

        // [popal image][iret frame]
        auto* frame = reinterpret_cast<u32*>(static_cast<usz>(kernel_stack_top));

        frame -= 5;
        frame[0] = saved.eip;
        frame[1] = user_code_selector;
        frame[2] = saved.eflags;
        frame[3] = saved.esp;
        frame[4] = user_data_selector;

        frame -= 8;
        // popal restores edi, esi, ebp, skips esp, then ebx, edx, ecx, eax -
        // lowest address first.
        frame[0] = saved.edi;
        frame[1] = saved.esi;
        frame[2] = saved.ebp;
        frame[3] = 0; // popal discards the saved esp
        frame[4] = saved.ebx;
        frame[5] = saved.edx;
        frame[6] = saved.ecx;
        frame[7] = 0; // child's fork() returns 0: eax

        value->esp     = reinterpret_cast<u32>(frame);
        value->eip     = reinterpret_cast<u32>(&context_fork_iret);
        value->fs_base = saved.fs_base;
        value->user    = true;

        // The child inherits the parent's live FP state (this runs on the
        // parent's thread); the switch-in restores it with FXSAVE/FXRSTOR.
        asm volatile("fxsave %0" : "=m"(value->fx));

        return true;
    }

    void context_destroy(context* value) {
        delete value;
    }

    user_context caller_image(const syscall_return& image, u64 rdi, u64 rsi, u64 rdx,
                              u64 r10, u64 r8, u64 r9, u64 fs_base) {
        user_context result{};

        auto& saved = *reinterpret_cast<saved_user_image*>(result.data());

        // On i386 the ABI registers are ebx, ecx, edx, esi, edi, ebp, and the
        // syscall layer hands them back through the generic argument slots.
        saved.ebx = static_cast<u32>(rdi);
        saved.ecx = static_cast<u32>(rsi);
        saved.edx = static_cast<u32>(rdx);
        saved.esi = static_cast<u32>(r10);
        saved.edi = static_cast<u32>(r8);
        saved.ebp = static_cast<u32>(r9);

        // The fork child resumes at the parent's return address after the
        // trap - an image that left eip/esp zero started every child at
        // address zero (the tty-exec SIGSEGV at eip=0).
        saved.eip     = static_cast<u32>(image.instruction_pointer());
        saved.eflags  = static_cast<u32>(image.flags());
        saved.esp     = static_cast<u32>(image.stack_pointer());
        saved.fs_base = static_cast<u32>(fs_base);

        return result;
    }

    // ---- signal context ---------------------------------------------------
    //
    // The i686 signal frame is the arch overlay's astia_i686_signal_context_t.
    // Delivery is part of the ring-3 path; these encode/validate the image
    // so the generic signal code has its port contract.

    usz signal_context_bytes() {
        return sizeof(astia_i686_signal_context_t);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& saved = *static_cast<astia_i686_signal_context_t*>(storage);

        saved           = {};
        saved.eax       = static_cast<u32>(result);
        saved.ebx       = image.raw_.ebx;
        saved.ecx       = image.raw_.ecx;
        saved.edx       = image.raw_.edx;
        saved.esi       = image.raw_.esi;
        saved.edi       = image.raw_.edi;
        saved.ebp       = image.raw_.ebp;
        saved.eip       = image.raw_.eip;
        saved.esp       = image.raw_.esp;
        saved.eflags    = image.raw_.eflags;
        saved.blocked   = blocked;
        saved.alt_stack = alt_stack ? 1u : 0u;

        capture_fp(saved);
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& saved = *static_cast<astia_i686_signal_context_t*>(storage);

        const bool from_user = (frame.cs & 3u) != 0;

        saved     = {};
        saved.eax = frame.eax;
        saved.ebx = frame.ebx;
        saved.ecx = frame.ecx;
        saved.edx = frame.edx;
        saved.esi = frame.esi;
        saved.edi = frame.edi;
        saved.ebp = frame.ebp;
        saved.eip = frame.eip;
        saved.esp = from_user ? frame.esp_user : frame.esp;
        // iret loads EFLAGS straight from the return image: never carry
        // privileged bits back out, even from a real fault frame.
        saved.eflags    = frame.eflags & ~privileged_eflags;
        saved.blocked   = blocked;
        saved.alt_stack = alt_stack ? 1u : 0u;
        saved.fault_eip = frame.eip;

        capture_fp(saved);
    }

    extern "C" void astia_i686_restore_signal_fp(const void* storage) {
        if (storage == nullptr)
            return;

        restore_fp(*static_cast<const astia_i686_signal_context_t*>(storage));
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& saved = *static_cast<const astia_i686_signal_context_t*>(storage);

        if (saved.eip == 0 || saved.esp == 0 ||
            saved.eip >= user_layout_policy::address_limit ||
            saved.esp >= user_layout_policy::address_limit)
            return state;

        state.valid = true;
        // A fault image that still resumes at the faulting instruction has
        // not been handled: sigreturn must take the default action instead
        // of re-executing it forever (compare the armv7/x86_64 ports).
        state.faults    = saved.fault_eip != 0 && saved.eip == saved.fault_eip;
        state.blocked   = saved.blocked;
        state.alt_stack = saved.alt_stack != 0;

        return state;
    }

    void syscall_return::apply_to(interrupt_frame& frame, i64 result) noexcept {
        const bool from_user = (frame.cs & 3u) != 0;

        if (raw_.mode == static_cast<u32>(return_mode::ordinary)) {
            frame.eip    = raw_.eip;
            frame.eflags = raw_.eflags;

            if (from_user)
                frame.esp_user = raw_.esp;
            else
                frame.esp = raw_.esp;

            frame.eax = static_cast<u32>(result);

            return;
        }

        // Signal entry and sigreturn replace the interrupted register image.
        frame.eax = raw_.eax;
        frame.ebx = raw_.ebx;
        frame.ecx = raw_.ecx;
        frame.edx = raw_.edx;
        frame.esi = raw_.esi;
        frame.edi = raw_.edi;
        frame.ebp = raw_.ebp;
        frame.eip = raw_.eip;

        if (from_user)
            frame.esp_user = raw_.esp;
        else
            frame.esp = raw_.esp;

        if (raw_.mode == static_cast<u32>(return_mode::signal)) {
            frame.eflags = handler_entry_flags(raw_.eflags);

            if (!from_user || raw_.esp == 0)
                return;

            // i386 cdecl handler entry, at the delivered stack:
            //   [esp] restorer, [esp+4] signo, [esp+8] info, [esp+12] context.
            auto* slots = reinterpret_cast<volatile u32*>(static_cast<usz>(raw_.esp));

            slots[0] = raw_.restorer;
            slots[1] = raw_.signo;
            slots[2] = raw_.info;
            slots[3] = raw_.context;

            // The current libc signal trampoline passes the context to
            // SYS_SIGRETURN in %ebx (callee-saved across the handler), so
            // enter with it there too; the saved context restores the
            // interrupted %ebx on sigreturn.
            frame.ebx = static_cast<u32>(raw_.context);

            return;
        }

        frame.eflags = restored_user_flags(raw_.eflags);
    }
} // namespace astia::arch
