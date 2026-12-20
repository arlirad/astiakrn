#include "context.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/exception_frame.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>
#include <astia/mm/heap.hpp>

namespace astia::arch {
    namespace {
        // r4-r12 plus the return address: ten words keeps the frame 8-byte
        // aligned for the AAPCS call into the entry function.
        constexpr u32 frame_words = 10;

        constexpr u32 entry_index     = 0; // r4
        constexpr u32 argument_index  = 1; // r5
        constexpr u32 argument0_index = 3; // r7
        constexpr u32 argument1_index = 4; // r8
        constexpr u32 link_index      = 9; // restored into pc

        // Forked user context, from the restored stack pointer: the switch
        // frame, the banked user sp/lr, then the exception frame the fork
        // trampoline pops on its way back to user mode.
        constexpr u32 fork_user_sp_index     = frame_words;
        constexpr u32 fork_user_lr_index     = frame_words + 1;
        constexpr u32 fork_frame_word_offset = frame_words + 2;
        constexpr u32 fork_frame_words =
            fork_frame_word_offset + armv7::exception_frame_size / sizeof(u32);

        static_assert(sizeof(context) == 69 * sizeof(u32));
        static_assert(__builtin_offsetof(context, sp) == 0);
        static_assert(__builtin_offsetof(context, tpidr) == sizeof(u32));
        static_assert(__builtin_offsetof(context, user_sp) == 2 * sizeof(u32));
        static_assert(__builtin_offsetof(context, user_lr) == 3 * sizeof(u32));
        static_assert(__builtin_offsetof(context, vfp) == 4 * sizeof(u32));
        static_assert(__builtin_offsetof(context, vfp.fpscr) == 4 * sizeof(u32));
        static_assert(__builtin_offsetof(context, vfp.d) == 5 * sizeof(u32));
        static_assert(fork_frame_words * sizeof(u32) ==
                      (frame_words + 2) * sizeof(u32) + armv7::exception_frame_size);

        constexpr u32 context_pool_size = 8;

        context context_pool[context_pool_size]{};
        bool    context_pool_used[context_pool_size]{};

        /// The resumable user image: the syscall return layout plus the thread
        /// pointer.  It must fit the generic opaque buffer.
        struct user_image {
            u32 mode;
            u32 r[7];
            u32 pc;
            u32 cpsr;
            u32 sp;
            u32 callee[7];
            u32 fp;
            u32 lr;
            u32 tpidr;
        };

        static_assert(sizeof(user_image) <= max_user_context_bytes);

        // The session image is the C syscall ABI mirror plus the thread
        // pointer: pin every field so a reorder here cannot drift from
        // astia_armv7_syscall_image_t (the restorer/cmsghdr class of bug).
        static_assert(__builtin_offsetof(user_image, mode) == 0);
        static_assert(__builtin_offsetof(user_image, r) == 4);
        static_assert(__builtin_offsetof(user_image, pc) == 32);
        static_assert(__builtin_offsetof(user_image, cpsr) == 36);
        static_assert(__builtin_offsetof(user_image, sp) == 40);
        static_assert(__builtin_offsetof(user_image, callee) == 44);
        static_assert(__builtin_offsetof(user_image, fp) == 72);
        static_assert(__builtin_offsetof(user_image, lr) == 76);
        static_assert(__builtin_offsetof(user_image, tpidr) == 80);
        static_assert(sizeof(user_image) ==
                      sizeof(astia_armv7_syscall_image_t) + sizeof(u32));

        [[nodiscard]] bool prepare_frame(context* value, u64 stack_top, u64 link,
                                         u64 entry, u64 argument) {
            if (value == nullptr || stack_top == 0 || entry == 0 || (stack_top & 7u) != 0)
                return false;

            auto* frame =
                reinterpret_cast<u32*>(static_cast<usz>(stack_top)) - frame_words;

            for (u32 index = 0; index < frame_words; ++index) {
                frame[index] = 0;
            }

            frame[entry_index]    = static_cast<u32>(entry);
            frame[argument_index] = static_cast<u32>(argument);
            frame[link_index]     = static_cast<u32>(link);

            value->sp = static_cast<u32>(reinterpret_cast<usz>(frame));
            // A fresh context starts with a cleared VFP file; the switch
            // installs it before the thread's first instruction runs.
            value->vfp = {};

            return true;
        }

        [[nodiscard]] u32* frame_of(context* value) {
            if (value == nullptr || value->sp == 0)
                return nullptr;

            return reinterpret_cast<u32*>(static_cast<usz>(value->sp));
        }

        /// USR/SYS share the banked r13/r14.  Called from SVC mode, these
        /// reach the interrupted user state without touching the supervisor
        /// stack; IRQs stay masked across the mode hops (SYS shares the SVC
        /// CPSR).
        [[nodiscard]] u32 read_user_sp() {
            u32 value = 0;

            // Force a scratch register: letting the compiler pick an
            // operand register can hand us sp or lr, which the SYS-mode
            // switch itself uses.
            register u32 scratch asm("r0") = 0;

            __asm__ volatile("cps #0x1f\n\tmov r0, sp\n\tcps #0x13"
                             : "=r"(scratch)
                             :
                             : "memory");

            value = scratch;

            return value;
        }

        [[nodiscard]] u32 read_user_lr() {
            u32 value = 0;

            register u32 scratch asm("r1") = 0;

            __asm__ volatile("cps #0x1f\n\tmov r1, lr\n\tcps #0x13"
                             : "=r"(scratch)
                             :
                             : "memory");

            value = scratch;

            return value;
        }

        void write_user_bank(u32 stack, u32 link) {
            register u32 stack_reg asm("r0") = stack;
            register u32 link_reg asm("r1")  = link;

            __asm__ volatile("cps #0x1f\n\tmov sp, r0\n\tmov lr, r1\n\tcps #0x13"
                             :
                             : "r"(stack_reg), "r"(link_reg)
                             : "memory");
        }
    } // namespace

    void context_save_user_bank(context* value) {
        if (value == nullptr)
            return;

        value->user_sp = read_user_sp();
        value->user_lr = read_user_lr();
    }

    void context_restore_user_bank(context* value) {
        if (value == nullptr)
            return;

        write_user_bank(value->user_sp, value->user_lr);
    }

    usz user_context_bytes() {
        return sizeof(user_image);
    }

    u64 user_resume_flags() {
        return 0x10; // USR mode
    }

    context* context_create() {
        // The static pool serves early boot, before the heap exists.  Runtime
        // threads (services, forks) come from the heap: a fixed pool of eight
        // runs out as soon as a few processes are alive and makes fork fail
        // with EAGAIN.
#if defined(ASTIA_ARMV7_GENERIC)
        if (mm::heap::ready()) {
            if (context* value = new context{})
                return value;
        }
#endif

        for (u32 index = 0; index < context_pool_size; ++index) {
            if (!context_pool_used[index]) {
                context_pool_used[index] = true;
                context_pool[index]      = context{};

                return &context_pool[index];
            }
        }

        return nullptr;
    }

    void context_reset_fp(context* value) {
        static const vfp_state empty{};

        if (value != nullptr)
            value->vfp = empty;

        // A pending VFP exception belongs to the old image, and the restore
        // below cannot run while FPEXC.EX is set: clear EX first (EN stays
        // enabled), then install the empty file.
        u32 fpexc = 0;

        __asm__ volatile(".fpu vfpv4\n\tvmrs %0, fpexc" : "=r"(fpexc));

        fpexc &= ~0x80000000u;

        __asm__ volatile(".fpu vfpv4\n\tvmsr fpexc, %0\n\tisb" : : "r"(fpexc) : "memory");

        // Install the empty file into the live registers as well: the new
        // image must not read the previous one's VFP registers.
        armv7::armv7_vfp_restore(&empty);
    }

    void context_destroy(context* value) {
        for (u32 index = 0; index < context_pool_size; ++index) {
            if (&context_pool[index] == value) {
                context_pool_used[index] = false;
                context_pool[index]      = context{};

                return;
            }
        }

#if defined(ASTIA_ARMV7_GENERIC)
        delete value;
#endif
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        return prepare_frame(value, stack_top,
                             static_cast<u64>(reinterpret_cast<usz>(
                                 &armv7::armv7_context_kernel_bootstrap)),
                             entry, 0);
    }

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        return context_prepare_user_start(value, kernel_stack_top, user_stack_top, entry,
                                          fs_base, 0, 0);
    }

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        if (!prepare_frame(value, kernel_stack_top,
                           static_cast<u64>(reinterpret_cast<usz>(
                               &armv7::armv7_context_user_bootstrap)),
                           entry, user_stack_top))
            return false;

        value->tpidr = static_cast<u32>(fs_base);

        u32* frame = frame_of(value);

        frame[argument0_index] = static_cast<u32>(argument0);
        frame[argument1_index] = static_cast<u32>(argument1);

        return true;
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->tpidr = static_cast<u32>(fs_base);
    }

    void context_activate_fs_base(const context* value, syscall_return&) {
        if (value == nullptr)
            return;

        // TPIDRURO holds the user thread pointer.  Only a thread resuming
        // its own saved frame (execve) may write it; another thread's TLS is
        // installed when its context is switched in.
        __asm__ volatile("mcr p15, 0, %0, c13, c0, 3" : : "r"(value->tpidr) : "memory");
    }

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        if (value == nullptr || image == nullptr ||
            kernel_stack_top < fork_frame_words * sizeof(u32) ||
            (kernel_stack_top & 7u) != 0)
            return false;

        const auto& in = *static_cast<const user_image*>(image->data());

        auto* words =
            reinterpret_cast<u32*>(static_cast<usz>(kernel_stack_top)) - fork_frame_words;

        for (u32 index = 0; index < fork_frame_words; ++index) {
            words[index] = 0;
        }

        words[link_index] = static_cast<u32>(
            reinterpret_cast<usz>(&armv7::armv7_context_user_fork_bootstrap));

        words[fork_user_sp_index] = in.sp;
        words[fork_user_lr_index] = in.lr;

        auto& frame =
            *reinterpret_cast<armv7::exception_frame*>(words + fork_frame_word_offset);

        frame.r[0] = 0; // the child's fork() returns 0

        for (u32 index = 1; index < 7; ++index) {
            frame.r[index] = in.r[index];
        }

        for (u32 index = 0; index < 7; ++index) {
            frame.r[4 + index] = in.callee[index];
        }

        frame.r[11] = in.fp;
        frame.r[12] = 0;
        frame.lr    = in.lr;
        frame.pc    = in.pc;
        frame.cpsr  = in.cpsr;

        value->sp    = static_cast<u32>(reinterpret_cast<usz>(words));
        value->tpidr = in.tpidr;

        // The child inherits the parent's hardware floating-point file.  The
        // parent is the running thread here, so the live registers are its
        // state (a preempted parent is restored before it resumes).
        armv7::armv7_vfp_save(&value->vfp);

        return true;
    }

    extern "C" void context_switch(context* old_context, const context* next_context) {
        armv7::armv7_context_switch(old_context, const_cast<context*>(next_context));
    }

    user_context caller_image(const syscall_return& image, u64 x0, u64 x1, u64 x2, u64 x3,
                              u64 x4, u64 x5, u64 fs_base) {
        user_context result;

        auto& out = *static_cast<user_image*>(result.data());

        out      = user_image{};
        out.r[0] = static_cast<u32>(x0);
        out.r[1] = static_cast<u32>(x1);
        out.r[2] = static_cast<u32>(x2);
        out.r[3] = static_cast<u32>(x3);
        out.r[4] = static_cast<u32>(x4);
        out.r[5] = static_cast<u32>(x5);
        out.pc   = image.raw_.pc;
        out.cpsr = image.raw_.cpsr;
        out.sp   = image.raw_.sp;

        for (u32 index = 0; index < 7; ++index) {
            out.callee[index] = image.raw_.callee[index];
        }

        out.fp    = image.raw_.fp;
        out.lr    = image.raw_.lr;
        out.tpidr = static_cast<u32>(fs_base);

        return result;
    }

    u64 user_context::stack_pointer() const noexcept {
        return static_cast<const user_image*>(data())->sp;
    }
}

namespace astia::arch::armv7 {
    bool context_prepare(context& value, void* stack_top, context_entry entry,
                         void* argument) {
        return prepare_frame(
            &value, reinterpret_cast<u64>(stack_top),
            static_cast<u64>(reinterpret_cast<usz>(&armv7_context_bootstrap)),
            reinterpret_cast<u64>(entry), reinterpret_cast<u64>(argument));
    }
} // namespace astia::arch::armv7
