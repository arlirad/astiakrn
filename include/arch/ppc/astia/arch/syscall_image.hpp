#pragma once

#include <astia/arch/signal_context.h>
#include <astia/common.hpp>

#include <concepts>

// ppc32 syscall return image.  The Book E/EABI convention is: syscall number
// in r0, arguments in r3..r8, return value in r3, resume point in SRR0/SRR1
// and the interrupted stack in r1.  The callee-saved integer set (r14..r31)
// is part of the image so fork can hand the child the parent's whole
// non-volatile state.  The layout lines up with the kernel's generic
// syscall_return prefix (which is opaque to generic code).
namespace astia::arch {
    class user_context;

    /// Selects what the exit path does with the return image.
    enum class return_mode : u32 {
        ordinary  = 0,
        signal    = 1,
        sigreturn = 2,
    };

    namespace ppc {
        /// Stack pointer a user signal handler is entered with.  `slot` is the
        /// generic return-address slot just below the saved signal context;
        /// its page has already been written, so it is mapped, writable and
        /// private.  The ppc32 ABI enters a function with a 16-byte aligned SP
        /// and an 8-byte linkage area above it: enter one 16-byte slot lower
        /// and terminate the back chain and LR save word (the handler returns
        /// through LR, which the entry sets to the restorer).  The slot and
        /// the linkage area share a page, so these stores cannot fault.
        inline u32 signal_entry_stack(u32 slot) {
            const u32 slot_page = slot & ~0xfffu;
            u32       entry     = (slot - 8u) & ~15u;

            // A slot in the first 8 bytes of its page would put the entry
            // slot in the page below, which need not be mapped: clamp up to
            // the slot's own page base (16-byte aligned, still below slot).
            if (entry < slot_page)
                entry = slot_page;

            auto* linkage = reinterpret_cast<volatile u32*>(entry);

            linkage[0] = 0;
            linkage[1] = 0;

            return entry;
        }
    } // namespace ppc

    /// The rest of the caller's integer state that a syscall-exit signal
    /// can interrupt and sigreturn must resume: the caller-saved GPRs the
    /// argument window does not cover (r0, r9..r12), the ABI-reserved
    /// compiler TLS base r2, XER and CTR.  r0 is the syscall number at the
    /// trap instruction; it is ABI-volatile on return, but the image keeps
    /// the interrupted value so a resumed context is complete.  r2 is not
    /// volatile: @tprel codegen addresses the static TLS block through it.
    struct resume_registers {
        u32 r0;
        u32 r2;
        u32 r9;
        u32 r10;
        u32 r11;
        u32 r12;
        u32 xer;
        u32 ctr;
    };

    static_assert(sizeof(resume_registers) == 8 * sizeof(u32));

    /// Return-side register image of a ring-3 caller on ppc32.  The generic
    /// code only selects a return path or adopts a signal context; the entry
    /// owns the byte layout.
    class syscall_return {
        public:
        static constexpr usz bytes = 39 * sizeof(u32);

        void set_mode(return_mode mode) noexcept {
            raw_.mode = static_cast<u32>(mode);
        }

        return_mode mode() const noexcept {
            return static_cast<return_mode>(raw_.mode);
        }

        u64 stack_pointer() const noexcept {
            return raw_.sp;
        }

        void set_resume_point(u64 srr0, u64 sp, u64 srr1) noexcept {
            raw_.srr0 = static_cast<u32>(srr0);
            raw_.sp   = static_cast<u32>(sp);
            raw_.srr1 = static_cast<u32>(srr1);
        }

        void enter_signal(u64 handler, u64 stack, u64 signo, u64 info, u64 context,
                          u64 restorer) noexcept {
            raw_.mode   = static_cast<u32>(return_mode::signal);
            raw_.gpr[0] = static_cast<u32>(signo);
            raw_.gpr[1] = static_cast<u32>(info);
            raw_.gpr[2] = static_cast<u32>(context);
            raw_.gpr[3] = 0;
            raw_.gpr[4] = 0;
            raw_.gpr[5] = 0;
            raw_.srr0   = static_cast<u32>(handler);
            raw_.sp     = ppc::signal_entry_stack(static_cast<u32>(stack));

            // The rfi that enters the handler restores MSR from srr1
            // wholesale.  srr1 is the interrupted MSR captured by the syscall
            // vector (Book E puts the complete old MSR in SRR1), and a
            // syscall can only come from problem state, so it already
            // describes a user context.  Force PR and EE anyway: the handler
            // must run in user mode with interrupts open even if the resume
            // image was rewritten on the way out (execve does).  Do not
            // rebuild the word from the live kernel MSR the way user_msr()
            // does for first entry: during delivery the kernel may have EE
            // masked and its own translation space selected, and none of
            // that may leak into the handler.  The interrupted image itself
            // is saved in `context` before this runs, so sigreturn still
            // restores it unchanged.
            constexpr u32 msr_problem_state      = 1u << 14; // MSR[PR]
            constexpr u32 msr_external_interrupt = 1u << 15; // MSR[EE]

            raw_.srr1 |= msr_problem_state | msr_external_interrupt;

            for (u32& value : raw_.callee) {
                value = 0;
            }

            raw_.lr = static_cast<u32>(restorer);
        }

        i64 restore_signal(const void* storage) noexcept {
            if (storage == nullptr)
                return -1;

            raw_      = *static_cast<const layout*>(storage);
            raw_.mode = static_cast<u32>(return_mode::sigreturn);

            // The FPR tail lives past the 39-word image and the signal
            // bookkeeping: install it from the full context, not from raw_.
            // The helper re-checks the version word and MSR[FP] before
            // touching a register, so a forged tail executes no FP
            // instruction.
            const auto* fp = reinterpret_cast<const astia_ppc_signal_fp_t*>(
                static_cast<const u8*>(storage) + sizeof(astia_ppc_signal_context_t));

            astia_ppc_restore_signal_fp(fp, raw_.srr1);

            return static_cast<i64>(static_cast<i32>(raw_.gpr[0]));
        }

        u32 thread_pointer() const noexcept {
            return raw_.tp;
        }

        void set_thread_pointer(u64 tp) noexcept {
            raw_.tp = static_cast<u32>(tp);
        }

        /// r2, the compiler's TLS base derived from the thread pointer.
        u32 tls_base() const noexcept {
            return raw_.resume.r2;
        }

        void set_tls_base(u32 base) noexcept {
            raw_.resume.r2 = base;
        }

        /// Round-trip the trap frame's r13 save slot through the image.  The
        /// syscall entry captures it, and applies it again on return so
        /// execve can replace the thread pointer of the resumed frame.
        template <typename Frame>
        void capture_thread_pointer(const Frame& frame) noexcept {
            raw_.tp = frame.gpr13;
        }

        template <typename Frame>
        void apply_thread_pointer(Frame& frame) const noexcept {
            frame.gpr13 = raw_.tp;
        }

        private:
        struct layout {
            u32              mode;
            u32              gpr[6];     ///< r3..r8 (return value / syscall arguments).
            u32              srr0;       ///< Interrupted NIP.
            u32              srr1;       ///< Interrupted MSR.
            u32              sp;         ///< Interrupted r1.
            u32              callee[18]; ///< r14..r31.
            u32              lr;
            u32              cr;
            u32              tp; ///< Interrupted r13 (thread pointer).
            resume_registers resume;
        };

        // The ppc32 syscall-return ABI, word by word.  vectors.S SYSCALL_*
        // constants describe the frame the assembly saves/restores; this
        // layout is what the entry copies them into and what restore_signal
        // adopts wholesale.  b2e38d7a grew it 31 -> 39 words (r0, r2,
        // r9..r12, XER, CTR); a66e880b fixed a restore that read `blocked`
        // (word 39) as tp (word 30) after tp was appended.  Size alone does
        // not catch a same-size reorder, so pin every word.
        static_assert(sizeof(layout) == bytes);
        // The signal context is this image plus blocked/flags/fault_srr0,
        // and the FP tail starts after that whole prefix.
        static_assert(sizeof(layout) + 3 * sizeof(u32) ==
                      sizeof(astia_ppc_signal_context_t));
        static_assert(__builtin_offsetof(layout, mode) == 0); // word 0
        static_assert(__builtin_offsetof(layout, gpr) == 4);  // words 1..6
        static_assert(__builtin_offsetof(layout, gpr[5]) == 24);
        static_assert(__builtin_offsetof(layout, srr0) == 28);   // word 7
        static_assert(__builtin_offsetof(layout, srr1) == 32);   // word 8
        static_assert(__builtin_offsetof(layout, sp) == 36);     // word 9
        static_assert(__builtin_offsetof(layout, callee) == 40); // words 10..27
        static_assert(__builtin_offsetof(layout, callee[17]) == 108);
        static_assert(__builtin_offsetof(layout, lr) == 112);     // word 28
        static_assert(__builtin_offsetof(layout, cr) == 116);     // word 29
        static_assert(__builtin_offsetof(layout, tp) == 120);     // word 30
        static_assert(__builtin_offsetof(layout, resume) == 124); // word 31
        static_assert(__builtin_offsetof(layout, resume.r0) == 124);
        static_assert(__builtin_offsetof(layout, resume.r2) == 128);
        static_assert(__builtin_offsetof(layout, resume.r9) == 132);
        static_assert(__builtin_offsetof(layout, resume.r10) == 136);
        static_assert(__builtin_offsetof(layout, resume.r11) == 140);
        static_assert(__builtin_offsetof(layout, resume.r12) == 144);
        static_assert(__builtin_offsetof(layout, resume.xer) == 148);
        static_assert(__builtin_offsetof(layout, resume.ctr) == 152); // word 38

        layout raw_{};

        friend user_context caller_image(const syscall_return& image, u64, u64, u64, u64,
                                         u64, u64, u64);
        friend void capture_signal_context(void* storage, const syscall_return& image,
                                           i64 result, u32 blocked, bool alt_stack);
        friend void syscall_entry_capture(syscall_return& image, const u64* args,
                                          u64 srr0, u64 srr1, u64 sp, const u64* callee,
                                          u64 lr, u64 cr, resume_registers resume);
        friend void syscall_entry_return(syscall_return& image, u64* args, u64& srr0,
                                         u64& srr1, u64& sp, u64* callee, u64& lr,
                                         u64& cr, resume_registers& resume, i64 result);
    };

    static_assert(sizeof(syscall_return) == syscall_return::bytes);

    template <typename Image>
    concept syscall_return_image = requires(Image image) {
        { image.set_mode(return_mode::ordinary) };
        { image.mode() } -> std::same_as<return_mode>;
        { image.stack_pointer() } -> std::convertible_to<u64>;
        { image.set_resume_point(u64{}, u64{}, u64{}) };
        { image.enter_signal(u64{}, u64{}, u64{}, u64{}, u64{}, u64{}) };
        { image.restore_signal(static_cast<const void*>(nullptr)) } -> std::same_as<i64>;
    };

    static_assert(syscall_return_image<syscall_return>);
} // namespace astia::arch
