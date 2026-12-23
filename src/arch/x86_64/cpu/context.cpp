#include <astia/api/signal.h>
#include <astia/arch/context.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/syscall_image.hpp>

#include "exception_fixup.hpp"
#include "gdt.hpp"

namespace astia::arch {
    extern "C" void context_user_iret();
    extern "C" void astia_fork_iret();

    /// x86_64 cooperative kernel context: the callee-saved registers,
    /// stack pointer, and resume/entry instruction pointer.  This
    /// definition is intentionally private to the architecture port.
    /// The asm switch below uses only the fixed offsets 0..56.
    struct context {
        u64 rbx = 0;
        u64 rbp = 0;
        u64 r12 = 0;
        u64 r13 = 0;
        u64 r14 = 0;
        u64 r15 = 0;
        u64 rsp = 0;
        u64 rip = 0;
        // Ring-3 thread pointer (%fs base) for the process's static TLS.
        u64 fs_base = 0;

        // Ring-3 contexts own FP/SSE state — compilers emit SSE freely
        // under the x86-64 ABI — so switching between two of them must
        // swap the FXSAVE image too.  Kernel contexts never touch xmm
        // (-mgeneral-regs-only) and leave this alone.
        bool user = false;
        alignas(16) u8 fx[512]{};
    };

    extern "C" void astia_context_switch_raw(context*, const context*);

    void context_switch(context* old_context, const context* next_context) {
        // FXSAVE out / FXRSTOR in around the asm register switch.  The
        // next thread's FP state is loaded before the switch itself —
        // safe because kernel code carries no xmm/x87 use into that
        // window, and interrupts land in the same xmm-free kernel.
        if (old_context != nullptr && old_context->user) {
            asm volatile("fxsave64 %0" : "=m"(old_context->fx));
        }

        if (next_context != nullptr && next_context->user) {
            asm volatile("fxrstor64 %0" : : "m"(next_context->fx));

            // The kernel never touches %fs (-mgeneral-regs-only), so the
            // MSR carries whichever user thread ran last: load the
            // incoming thread's static-TLS thread pointer before the
            // switch takes us into its ring-3 code.  A context without
            // TLS zeroes it — no userspace code reaches %fs then.
            constexpr u32 ia32_fs_base = 0xC0000100u;
            const u32     low          = static_cast<u32>(next_context->fs_base);
            const u32     high         = static_cast<u32>(next_context->fs_base >> 32);

            asm volatile("wrmsr" : : "c"(ia32_fs_base), "a"(low), "d"(high) : "memory");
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

        asm volatile("fxrstor64 %0" : : "m"(empty) : "memory");
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->fs_base = fs_base;
    }

    void context_activate_fs_base(const context* value, syscall_return&) {
        if (value == nullptr)
            return;

        // IA32_FS_BASE holds the user thread pointer.  Only a thread
        // resuming its own saved frame (execve) may write it; another
        // thread's TLS is installed when its context is switched in.
        constexpr u32 ia32_fs_base = 0xC0000100u;
        const u32     low          = static_cast<u32>(value->fs_base);
        const u32     high         = static_cast<u32>(value->fs_base >> 32);

        asm volatile("wrmsr" : : "c"(ia32_fs_base), "a"(low), "d"(high) : "memory");
    }

    u64 user_resume_flags() {
        return 0x202; // IF | reserved bit 1
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        if (value == nullptr || stack_top < sizeof(u64))
            return false;

        // context_switch jumps to `entry`; it does not call it. The SysV ABI
        // still expects RSP % 16 == 8 at the first instruction (as if a return
        // address had been pushed). Leaving RSP 16-byte aligned misaligns every
        // frame in the new thread and faults the first aligned SSE spill.
        value->rsp = stack_top - sizeof(u64);
        value->rip = entry;

        return true;
    }

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        if (value == nullptr || kernel_stack_top < 5 * sizeof(u64))
            return false;

        // context_switch jumps to the saved RIP.  The trampoline executes
        // iretq over this synthetic ring-3 frame.
        u64* frame = reinterpret_cast<u64*>(kernel_stack_top) - 5;

        frame[0]   = entry;
        frame[1]   = x86_64::user_code_selector;
        frame[2]   = 0x202; // IF + reserved bit
        frame[3]   = user_stack_top;
        frame[4]   = x86_64::user_data_selector;
        value->rsp = reinterpret_cast<u64>(frame);
        value->rip = reinterpret_cast<u64>(&context_user_iret);

        // Fresh-thread FP state: x87's default control word and MXCSR
        // with every exception masked.  FXRSTOR of an all-zero image
        // would unmask them all and kill the thread on the first
        // denormal.
        value->user    = true;
        value->fs_base = fs_base;

        const u16 fcw   = 0x037F;
        const u32 mxcsr = 0x1F80;

        __builtin_memset(value->fx, 0, sizeof value->fx);
        __builtin_memcpy(value->fx + 0, &fcw, sizeof fcw);
        __builtin_memcpy(value->fx + 24, &mxcsr, sizeof mxcsr);

        return true;
    }

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        if (!context_prepare_user(value, kernel_stack_top, user_stack_top - sizeof(u64),
                                  entry, fs_base))
            return false;

        // context_switch_raw restores r12 before entering the iretq
        // trampoline; user.S moves it into rdi.  r12 is caller-saved
        // by neither the kernel nor the initial C ABI entry, so this
        // does not leak a kernel pointer into the new thread.
        value->r12 = argument0;
        value->r13 = argument1;

        return true;
    }

    namespace {
        struct user_context_layout {
            u64 rip;
            u64 rflags;
            u64 rsp;
            u64 rbx;
            u64 rbp;
            u64 r12;
            u64 r13;
            u64 r14;
            u64 r15;
            u64 rdi;
            u64 rsi;
            u64 rdx;
            u64 r10;
            u64 r8;
            u64 r9;
            u64 fs_base;
        };

        static_assert(sizeof(user_context_layout) <= max_user_context_bytes);
    } // namespace

    usz user_context_bytes() {
        return sizeof(user_context_layout);
    }

    u64 user_context::stack_pointer() const noexcept {
        return static_cast<const user_context_layout*>(data())->rsp;
    }

    user_context caller_image(const syscall_return& image, u64 rdi, u64 rsi, u64 rdx,
                              u64 r10, u64 r8, u64 r9, u64 fs_base) {
        user_context result;

        auto& out = *static_cast<user_context_layout*>(result.data());

        out.rip     = image.raw_.rip;
        out.rflags  = image.raw_.rflags;
        out.rsp     = image.raw_.rsp;
        out.rbx     = image.raw_.rbx;
        out.rbp     = image.raw_.rbp;
        out.r12     = image.raw_.r12;
        out.r13     = image.raw_.r13;
        out.r14     = image.raw_.r14;
        out.r15     = image.raw_.r15;
        out.rdi     = rdi;
        out.rsi     = rsi;
        out.rdx     = rdx;
        out.r10     = r10;
        out.r8      = r8;
        out.r9      = r9;
        out.fs_base = fs_base;

        return result;
    }

    namespace {
        static_assert(sizeof(astia_x86_64_signal_context_t) <= max_signal_context_bytes);
        static_assert(sizeof(astia_x86_64_fx_t) == 512);
        static_assert(sizeof(astia_x86_64_signal_context_t) == 160 + 512);
        static_assert(alignof(astia_x86_64_signal_context_t) == 16);
        static_assert(__builtin_offsetof(astia_x86_64_signal_context_t, fx) == 160);
        static_assert(__builtin_offsetof(astia_x86_64_fx_t, mxcsr) == 24);
        static_assert(__builtin_offsetof(astia_x86_64_fx_t, st) == 32);
        static_assert(__builtin_offsetof(astia_x86_64_fx_t, xmm) == 160);

        constexpr u64 user_interrupt_flag = 1u << 9;

        const astia_x86_64_signal_context_t& saved_context(const void* storage) {
            return *static_cast<const astia_x86_64_signal_context_t*>(storage);
        }

        astia_x86_64_signal_context_t& saved_context(void* storage) {
            return *static_cast<astia_x86_64_signal_context_t*>(storage);
        }

        /// Load `image` with a recoverable fault window.  If the CPU raises
        /// #GP, apply_exception_fixup() resumes at astia_fxrstor_fixup, right
        /// after the load, instead of letting a ring-0 fault panic.  The
        /// rejected image is simply not applied; the old FP state stays live.
        extern "C" [[gnu::noinline]] void guarded_fxrstor(const void* image) {
            asm volatile(".global astia_fxrstor_fault_start\n"
                         ".global astia_fxrstor_fault_end\n"
                         ".global astia_fxrstor_fixup\n"
                         "astia_fxrstor_fault_start:\n"
                         "fxrstor64 (%[image])\n"
                         "astia_fxrstor_fault_end:\n"
                         "astia_fxrstor_fixup:\n"
                         :
                         : [image] "r"(image)
                         : "memory");
        }

        /// Reload an FXSAVE image.  The handler can edit the saved image, so
        /// MXCSR is untrusted: FXRSTOR raises #GP on a reserved bit, which in
        /// ring 0 would be a kernel fault.  Clamp it to the bits the CPU
        /// reports in MXCSR_MASK, and keep every exception masked when the
        /// image asks for none (the convention Linux follows, and cheap
        /// insurance against any later kernel FP use).
        void restore_fx(const astia_x86_64_fx_t& image) {
            alignas(16) astia_x86_64_fx_t sanitized = image;
            alignas(16) astia_x86_64_fx_t probe;

            asm volatile("fxsave64 %0" : "=m"(probe));

            // Intel SDM: when MXCSR_MASK reads 0 the default mask is
            // 0x0000FFBF (every defined bit but DAZ); Linux does the same in
            // fpu__init_system_mxcsr().  The live MXCSR is a value, not a
            // capability mask, so it cannot stand in here.
            const u32 supported = probe.mxcsr_mask != 0 ? probe.mxcsr_mask : 0x0000FFBFu;

            sanitized.mxcsr &= supported;

            if ((sanitized.mxcsr & 0x1F80u) == 0)
                sanitized.mxcsr |= 0x1F80u;

            guarded_fxrstor(&sanitized);
        }
    } // namespace

    usz signal_context_bytes() {
        return sizeof(astia_x86_64_signal_context_t);
    }

    i64 syscall_return::restore_signal(const void* storage) noexcept {
        const auto& saved = saved_context(storage);

        raw_.mode   = static_cast<u64>(return_mode::sigreturn);
        raw_.rdi    = saved.rdi;
        raw_.rsi    = saved.rsi;
        raw_.rdx    = saved.rdx;
        raw_.r10    = saved.r10;
        raw_.r8     = saved.r8;
        raw_.r9     = saved.r9;
        raw_.rip    = saved.rip;
        raw_.rflags = saved.rflags;
        raw_.rsp    = saved.rsp;
        raw_.rbx    = saved.rbx;
        raw_.rbp    = saved.rbp;
        raw_.r12    = saved.r12;
        raw_.r13    = saved.r13;
        raw_.r14    = saved.r14;
        raw_.r15    = saved.r15;

        // Last, after all bookkeeping: the handler may have edited the FX
        // image, and reloading it replaces the live x87/XMM/MXCSR state.
        restore_fx(saved.fx);

        return static_cast<i64>(saved.rax);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        auto&                         out = saved_context(storage);
        const syscall_return::layout& in  = image.raw_;

        out.rax       = static_cast<u64>(result);
        out.rbx       = in.rbx;
        out.rcx       = in.rip;
        out.rdx       = in.rdx;
        out.rsi       = in.rsi;
        out.rdi       = in.rdi;
        out.r8        = in.r8;
        out.r9        = in.r9;
        out.r10       = in.r10;
        out.r11       = in.rflags;
        out.r12       = in.r12;
        out.r13       = in.r13;
        out.r14       = in.r14;
        out.r15       = in.r15;
        out.rbp       = in.rbp;
        out.rip       = in.rip;
        out.rsp       = in.rsp;
        out.rflags    = in.rflags;
        out.blocked   = blocked;
        out.reserved  = alt_stack ? 1u : 0u;
        out.fault_rip = 0;

        // x87, XMM0-15 and MXCSR: the syscall path runs the kernel with
        // -mgeneral-regs-only, so the live FX state is still the caller's.
        asm volatile("fxsave64 %0" : "=m"(out.fx));
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        auto& out = saved_context(storage);

        out.rax       = frame.rax;
        out.rbx       = frame.rbx;
        out.rcx       = frame.rcx;
        out.rdx       = frame.rdx;
        out.rsi       = frame.rsi;
        out.rdi       = frame.rdi;
        out.r8        = frame.r8;
        out.r9        = frame.r9;
        out.r10       = frame.r10;
        out.r11       = frame.r11;
        out.r12       = frame.r12;
        out.r13       = frame.r13;
        out.r14       = frame.r14;
        out.r15       = frame.r15;
        out.rbp       = frame.rbp;
        out.rip       = frame.rip;
        out.rsp       = frame.rsp;
        out.rflags    = frame.rflags;
        out.blocked   = blocked;
        out.reserved  = (alt_stack ? 1u : 0u) | 2u;
        out.fault_rip = frame.rip;

        // The ISR path preserves only GPRs and the kernel never uses the FP
        // unit, so this is the faulting ring-3 program's FX state.
        asm volatile("fxsave64 %0" : "=m"(out.fx));
    }

    signal_restore_state validate_signal_context(const void* storage) {
        const auto& saved = saved_context(storage);

        signal_restore_state state;

        state.valid = saved.rip != 0 && saved.rsp != 0 && saved.rip < kernel_base &&
                      saved.rsp < kernel_base &&
                      (saved.rflags & user_interrupt_flag) != 0;
        state.faults    = (saved.reserved & 2u) != 0 && saved.rip == saved.fault_rip;
        state.blocked   = saved.blocked;
        state.alt_stack = (saved.reserved & 1u) != 0;

        return state;
    }

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        if (value == nullptr || image == nullptr || kernel_stack_top < 11 * sizeof(u64))
            return false;

        // The iretq frame the resume trampoline pops: the parent's
        // return point, flags, and stack — the child continues the
        // fork() caller as if nothing had happened, with rax = 0.
        const auto& in = *static_cast<const user_context_layout*>(image->data());

        u64* frame = reinterpret_cast<u64*>(kernel_stack_top) - 5;

        // Keep the syscall-preserved argument registers alongside the iret
        // frame.  They cannot live in the context object: the raw switch
        // deliberately exposes only the fixed callee-saved ABI, and the
        // trampoline has no context pointer after the switch.
        frame[-6]  = in.rdi;
        frame[-5]  = in.rsi;
        frame[-4]  = in.rdx;
        frame[-3]  = in.r10;
        frame[-2]  = in.r8;
        frame[-1]  = in.r9;
        frame[0]   = in.rip;
        frame[1]   = x86_64::user_code_selector;
        frame[2]   = in.rflags;
        frame[3]   = in.rsp;
        frame[4]   = x86_64::user_data_selector;
        value->rsp = reinterpret_cast<u64>(frame);
        value->rip = reinterpret_cast<u64>(&astia_fork_iret);

        // The raw switch restores these from the context, so the
        // parent's callee-saved image travels through it untouched.
        value->rbx = in.rbx;
        value->rbp = in.rbp;
        value->r12 = in.r12;
        value->r13 = in.r13;
        value->r14 = in.r14;
        value->r15 = in.r15;

        value->user    = true;
        value->fs_base = in.fs_base;

        // The kernel ran the parent's syscall without touching xmm
        // (-mgeneral-regs-only), so the live FP/SSE state IS the
        // parent's — snapshot it so the child inherits it (POSIX
        // forks register state, not just memory).
        asm volatile("fxsave64 %0" : "=m"(value->fx));

        return true;
    }

    void context_destroy(context* value) {
        delete value;
    }
} // namespace astia::arch
