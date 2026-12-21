// ppc64 architecture port for the generic kernel graph.
//
// Supplies the CPU primitives, the timer surface, the address-space
// constants and the kernel context implementation the generic code links
// against.  The pseries boot stage owns device setup.
#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/ppc64/hypercall.hpp>
#include <astia/arch/ppc64/pci.hpp>
#include <astia/arch/ppc64/timer.hpp>
#include <astia/arch/timer.hpp>
#include <astia/arch/timer_source.hpp>
#include <astia/arch/tls.hpp>
#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/dbg/panic_report.hpp>
#include <astia/log.hpp>

#include "context.hpp"
#include "context_pool.hpp"
#include "msr.hpp"
#include "user_image.hpp"

// Saves the live FP/vector register file into a context slot (context.S).
// context_prepare_fork calls it while the parent's user state is still live.
extern "C" void astia_ppc64_context_snapshot_fp(astia::arch::context* value);

// Per-CPU syscall stack tops, indexed by the hardware processor id (PIR) in
// the assembly 0xC00 entry.  One word per CPU: a shared word let concurrent
// syscalls on different CPUs build their frames on the same stack.
extern "C" astia::u64 __ppc64_syscall_stack_top[256];

// Scheduler entry that consumes a pending reschedule; weak so a bring-up
// image without the scheduler still links.
extern "C" void astia_reschedule_if_needed() __attribute__((weak));

namespace astia::arch {
    namespace {
        constexpr u32 max_cpus = platform::max_cpu_count;

        static_assert((max_cpus & (max_cpus - 1)) == 0,
                      "the PIR index mask needs a power-of-two CPU limit");
        static_assert(max_cpus == 256,
                      "exception.S indexes the syscall stacks with an 8-bit PIR mask");

        /// Hardware processor id (PIR, SPR 1023).  This is the only identity
        /// that is correct on an AP as well: a global boot-CPU index made
        /// local() read CPU0's state (and current_thread() return CPU0's
        /// thread) on every other CPU.
        u32 processor_id() {
            u32 value = 0;

            asm volatile("mfspr %0, 1023" : "=r"(value));

            return value & (max_cpus - 1);
        }

        struct per_cpu {
            volatile u32       interrupt_depth = 0;
            astia::atomic<u32> reschedule_pending{0};
            volatile bool      should_yield     = false;
            u64                kernel_stack_top = 0;
        };

        per_cpu cpus[max_cpus]{};
        u32     online_mask[max_cpus / 32]{};

        timer_hook tick_hook = nullptr;

        per_cpu& local() {
            return cpus[processor_id()];
        }

        // 64 slots covers every thread that can be live at once on a 256-CPU
        // machine many times over; slots are recycled, so this bounds
        // concurrency, not the number of threads ever created.
        ppc64::context_pool<context, 64> context_slots;

        /// A slot the pool currently owns.  Prepare may only rewrite the
        /// payload of such a slot: the magic/generation pair is what makes
        /// the pool's destroy ownership check meaningful.
        bool context_live(const context* value) {
            return value != nullptr && value->used && value->magic == context::live_magic;
        }

        void context_reset_payload(context* value) {
            const u64 generation = value->generation;

            *value = context{};

            value->used       = true;
            value->magic      = context::live_magic;
            value->generation = generation;
        }

        u64 decrementer_counter(void*) {
            return astia::arch::ppc64::timebase_read();
        }

        void decrementer_arm(void*, u64 relative_ticks) {
            asm volatile("mtdec %0" : : "r"(relative_ticks) : "memory");
        }

        timers::timer_source boot_timer_source() {
            return timers::timer_source{
                static_cast<u32>(astia::arch::ppc64::timebase_frequency()),
                ~u64{0},
                0x7fffffffull,
                nullptr,
                decrementer_counter,
                decrementer_arm,
                nullptr,
            };
        }
    } // namespace

    const char* machine_name() {
        return "ppc64";
    }

    // ppc64 ELFv2 reserves r13 as the thread pointer.  The TCB layout work is
    // part of the user-context milestone; the kernel graph does not use it.
    u64 tls_thread_pointer_offset() {
        return 0;
    }

    i64 tls_thread_pointer_delta(u64 lead, u64 tls_span) {
        // PowerPC ELFv2 TLS: lld encodes tprel = S - TLS_start - 0x7000 for
        // local-exec, so the thread pointer sits 0x7000 bytes into the
        // static TLS block (the TCB is at TP).  Measured on our toolchain:
        // a _Thread_local at the block start links to -0x7000.
        (void) lead;
        (void) tls_span;

        return 0x7000;
    }

    bool init_scheduler() {
        per_cpu& self = local();

        self.interrupt_depth  = 0;
        self.should_yield     = false;
        self.kernel_stack_top = 0;

        self.reschedule_pending.store(0, memory_order::release);

        cpu::note_online(processor_id());

        return true;
    }

    const u64 kernel_base      = 0;
    const u64 image_base       = 0x400000;
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = 0;

    mmio_window_bounds mmio_window() {
        return {0, 1ULL << 32};
    }

    mmio_window_bounds pci_high_window() {
        return {ppc64::mmio_window_base,
                ppc64::mmio_window_base + ppc64::mmio_window_size};
    }

    bool write_combining_supported() {
        return false;
    }

    void cpu::halt() {
        while (true) {
            asm volatile("or 1,1,1");
        }
    }

    void cpu::interrupts() {
        u64 value = 0;

        asm volatile("mfmsr %0" : "=r"(value));

        value |= 0x8000;

        asm volatile("mtmsrd %0, 1" : : "r"(value) : "memory");
        asm volatile("isync" : : : "memory");
    }

    void cpu::nointerrupts() {
        u64 value = 0;

        asm volatile("mfmsr %0" : "=r"(value));

        value &= ~static_cast<u64>(0x8000);

        asm volatile("mtmsrd %0, 1" : : "r"(value) : "memory");
        asm volatile("isync" : : : "memory");
    }

    void cpu::relax() noexcept {
        asm volatile("or 1,1,1");
    }

    void cpu::flush_write_combining() noexcept {
        asm volatile("sync" : : : "memory");
    }

    void cpu::store_fence() noexcept {
        asm volatile("lwsync" : : : "memory");
    }

    void cpu::full_fence() noexcept {
        asm volatile("sync" : : : "memory");
    }

    bool cpu::check_interrupts() {
        u64 value = 0;

        asm volatile("mfmsr %0" : "=r"(value));

        return (value & 0x8000) != 0;
    }

    void cpu::set_kernel_stack(u64 stack_top) {
        local().kernel_stack_top = stack_top;

        // The 0xC00 syscall entry is assembly and cannot walk per_cpu: it
        // indexes this array with the running CPU's PIR.
        __ppc64_syscall_stack_top[processor_id()] = stack_top;
    }

    void cpu::interrupt_enter() {
        per_cpu& state = local();

        state.interrupt_depth = state.interrupt_depth + 1;
    }

    void cpu::interrupt_exit() {
        per_cpu& state = local();

        if (state.interrupt_depth != 0)
            state.interrupt_depth = state.interrupt_depth - 1;

        if (state.interrupt_depth == 0 &&
            state.reschedule_pending.exchange(0, memory_order::acq_rel) != 0)
            state.should_yield = true;
    }

    bool cpu::in_interrupt() {
        return local().interrupt_depth != 0;
    }

    bool cpu::consume_should_yield() {
        per_cpu& state = local();

        const bool value = state.should_yield;

        state.should_yield = false;

        return value;
    }

    void cpu::request_reschedule() {
        request_local_reschedule();
    }

    void cpu::note_online(u32 cpu_index) {
        if (cpu_index >= max_cpus)
            return;

        online_mask[cpu_index / 32] |= 1u << (cpu_index % 32);
    }

    void cpu::note_offline(u32 cpu_index) {
        if (cpu_index >= max_cpus)
            return;

        online_mask[cpu_index / 32] &= ~(1u << (cpu_index % 32));
    }

    void cpu::request_local_reschedule() {
        local().reschedule_pending.store(1, memory_order::release);
    }

    bool cpu::consume_reschedule() {
        return local().reschedule_pending.exchange(0, memory_order::acq_rel) != 0;
    }

    u32 cpu::current_index() {
        return processor_id();
    }

    namespace platform {
        u32 online_cpu_count() {
            u32 count = 0;

            for (u32 index = 0; index < max_cpus; ++index) {
                if ((online_mask[index / 32] & (1u << (index % 32))) != 0)
                    ++count;
            }

            return count == 0 ? 1 : count;
        }

        namespace {
            // Direct PAPR terminal write for the panic path: the console
            // backend is not trustworthy once kpanic has been reached.
            void panic_putc(char value) {
                const u64 packed = static_cast<u64>(static_cast<u8>(value)) << 56;

                (void) ppc64::hypercall(0x58, 0, 1, packed, 0);
            }

            void panic_text(const char* text) {
                while (*text != '\0') {
                    panic_putc(*text++);
                }
            }

            void panic_hex(u64 value, u32 digits) {
                constexpr char hex[] = "0123456789abcdef";

                for (u32 index = digits; index > 0; --index) {
                    panic_putc(hex[(value >> ((index - 1) * 4)) & 0xf]);
                }
            }
        } // namespace

        void debug_exit(u32 status) {
            u64 link_register = 0;

            asm volatile("mflr %0" : "=r"(link_register));

            panic_text("\nppc64: DEBUG EXIT status=0x");
            panic_hex(status, 8);
            panic_text(" lr=0x");
            panic_hex(link_register, 16);
            panic_text(" backchain:");

            u64 frame_base = 0;
            u64 frame      = 0;

            asm volatile("mr %0, 1" : "=r"(frame));

            frame_base = frame;

            for (u32 depth = 0; depth < 8 && frame != 0; ++depth) {
                const volatile u64* record = reinterpret_cast<const volatile u64*>(frame);

                const u64 next = record[0];
                const u64 link = record[1];

                panic_text(" 0x");
                panic_hex(link, 16);

                if (next <= frame)
                    break;

                frame = next;
            }

            panic_text("\nstack:");

            for (u32 word = 0; word < 96; ++word) {
                const volatile u64* slot =
                    reinterpret_cast<const volatile u64*>(frame_base + word * 8);

                panic_text(" ");
                panic_hex(*slot, 16);
            }

            panic_text("\n");

            while (true) {
                cpu::halt();
            }
        }
    } // namespace platform

    bool init_interrupts() {
        // The pseries boot stage installs the IVT handlers before kmain.
        return true;
    }

    u64 timer_ticks() {
        return boot_timer_source().counter(nullptr);
    }

    u32 timer_hz() {
        return boot_timer_source().frequency_hz;
    }

    u64 timer_ns() {
        const u64 frequency = timer_hz();
        if (frequency == 0)
            return 0;

        const u64 ticks  = timer_ticks();
        const u64 second = ticks / frequency;
        const u64 remain = ticks % frequency;

        return second * 1000000000ULL + (remain * 1000000000ULL) / frequency;
    }

    u32 timer_resolution_ns() {
        const u64 frequency = timer_hz();

        return frequency == 0 ? 0 : static_cast<u32>(1000000000ULL / frequency);
    }

    void arm_next_event(u64 deadline_ns) {
        const timers::timer_source source = boot_timer_source();

        if (source.frequency_hz == 0 || source.arm == nullptr || deadline_ns == 0)
            return;

        const u64 now_ns = timer_ns();

        if (deadline_ns <= now_ns)
            return;

        u64 delta_ticks = 0;

        if (!timer_ns_to_ticks(deadline_ns - now_ns, source.frequency_hz, delta_ticks))
            return;

        const u64 longest = timer_max_interval(source);
        if (longest == 0)
            return;

        if (delta_ticks > longest)
            delta_ticks = longest;

        source.arm(source.context, delta_ticks);
    }

    timer_source current_timer_source() {
        return timer_source::generic;
    }

    bool register_timer_hook(timer_hook hook) {
        if (tick_hook != nullptr && tick_hook != hook)
            return false;

        tick_hook = hook;

        return true;
    }

    void notify_timer_tick() {
        if (tick_hook != nullptr)
            tick_hook(false);
    }

    /// rfid invariant shared by every user/kernel return: problem state
    /// exactly when the resume NIP is in the user window.  A violation means
    /// a corrupted context (crossed r14/LR, a stale pool slot, a forged
    /// signal image), so fail loudly before jumping anywhere.
    extern "C" void astia_ppc64_check_return(u64 srr0, u64 srr1) {
        if (ppc64::valid_return_image(srr0, srr1))
            return;

        astia::log::print(
            astia::log::level::panic,
            "ppc64: rfid invariant broken srr0=%llx srr1=%llx pr=%u user-range=%u", srr0,
            srr1, static_cast<u32>((srr1 & ppc64::msr_pr) != 0),
            static_cast<u32>(ppc64::in_user_range(srr0)));

        astia::dbg::report_current_panic();
        platform::debug_exit(0x741);
    }

    /// Decrementer hook: account the tick and, when the frame sits on the
    /// interrupted thread's own stack, let the scheduler act on the
    /// reschedule it requested.  Frames built on the per-CPU exception stack
    /// (user context, or kernel context in real mode) must not be left
    /// holding a switched-out context: their reschedule stays pending for
    /// the syscall exit to consume.
    namespace ppc64 {
        void report_exception_stack_usage();
    }

    extern "C" void astia_ppc64_decrementer_tick(u64 srr0, u64 srr1, u64 can_preempt) {
        astia_ppc64_check_return(srr0, srr1);

        // Debug: report the shared exception stack's high-water mark every
        // ~30 seconds of ticks so stack pressure is measurable without a crash.
        {
            static u64 report_ticks = 0;

            if ((++report_ticks % 3000) == 0)
                ppc64::report_exception_stack_usage();
        }

        const bool from_user = (srr1 & ppc64::msr_pr) != 0;

        cpu::interrupt_enter();

        if (tick_hook != nullptr)
            tick_hook(from_user);

        cpu::interrupt_exit();

        if (can_preempt != 0 && astia_reschedule_if_needed != nullptr)
            astia_reschedule_if_needed();
    }

    context* context_create() {
        return context_slots.create().value;
    }

    /// Optional ownership hooks the generic thread code uses when present:
    /// it captures the token at claim time and presents it at destruction, so
    /// a recycled slot cannot be freed by its previous owner.
    extern "C" u64 astia_context_claim_token(const context* value) {
        return context_live(value) ? value->generation : 0;
    }

    extern "C" bool astia_context_destroy_owned(context* value, u64 token) {
        return context_slots.destroy(value, token);
    }

    void context_reset_fp(context* value) {
        if (context_live(value)) {
            for (usz slot = 0; slot < context::vsx_slots; ++slot) {
                for (usz byte = 0; byte < sizeof value->vsx[slot]; ++byte) {
                    value->vsx[slot][byte] = 0;
                }
            }

            value->fpscr  = 0;
            value->vscr   = 0;
            value->vrsave = 0;
        }

        // Clear the live file too: every VSR (which covers the FPRs and the
        // AltiVec registers), then FPSCR and VSCR from the now-zero f0/v0.
        // The syscall path does not guarantee MSR[FP|VEC|VSX] (a hypercall
        // can leave VSX clear), so enable them with EE masked for the
        // register accesses and restore the caller's MSR afterwards.
        u64 saved_msr = 0;

        asm volatile("mfmsr %0" : "=r"(saved_msr));

        // FP (bit 50), VSX (bit 40) and Altivec (bit 38) all live in the low
        // word, exactly as context.S spells them (ori 0x2000, oris 0x0280);
        // EE (bit 48) is cleared while we touch the register file.
        constexpr u64 fp_vec_vsx = 0x02802000;
        const u64     vsx_msr    = (saved_msr | fp_vec_vsx) & ~(u64{1} << 15);

        // mtmsrd, not mtmsr: VSX lives in the high half of the 64-bit MSR and
        // the 32-bit form leaves that half untouched.
        asm volatile("mtmsrd %0; isync" : : "r"(vsx_msr));
        asm volatile("xxlxor 0, 0, 0\n\t"
                     "xxlxor 1, 1, 1\n\t"
                     "xxlxor 2, 2, 2\n\t"
                     "xxlxor 3, 3, 3\n\t"
                     "xxlxor 4, 4, 4\n\t"
                     "xxlxor 5, 5, 5\n\t"
                     "xxlxor 6, 6, 6\n\t"
                     "xxlxor 7, 7, 7\n\t"
                     "xxlxor 8, 8, 8\n\t"
                     "xxlxor 9, 9, 9\n\t"
                     "xxlxor 10, 10, 10\n\t"
                     "xxlxor 11, 11, 11\n\t"
                     "xxlxor 12, 12, 12\n\t"
                     "xxlxor 13, 13, 13\n\t"
                     "xxlxor 14, 14, 14\n\t"
                     "xxlxor 15, 15, 15\n\t"
                     "xxlxor 16, 16, 16\n\t"
                     "xxlxor 17, 17, 17\n\t"
                     "xxlxor 18, 18, 18\n\t"
                     "xxlxor 19, 19, 19\n\t"
                     "xxlxor 20, 20, 20\n\t"
                     "xxlxor 21, 21, 21\n\t"
                     "xxlxor 22, 22, 22\n\t"
                     "xxlxor 23, 23, 23\n\t"
                     "xxlxor 24, 24, 24\n\t"
                     "xxlxor 25, 25, 25\n\t"
                     "xxlxor 26, 26, 26\n\t"
                     "xxlxor 27, 27, 27\n\t"
                     "xxlxor 28, 28, 28\n\t"
                     "xxlxor 29, 29, 29\n\t"
                     "xxlxor 30, 30, 30\n\t"
                     "xxlxor 31, 31, 31\n\t"
                     "xxlxor 32, 32, 32\n\t"
                     "xxlxor 33, 33, 33\n\t"
                     "xxlxor 34, 34, 34\n\t"
                     "xxlxor 35, 35, 35\n\t"
                     "xxlxor 36, 36, 36\n\t"
                     "xxlxor 37, 37, 37\n\t"
                     "xxlxor 38, 38, 38\n\t"
                     "xxlxor 39, 39, 39\n\t"
                     "xxlxor 40, 40, 40\n\t"
                     "xxlxor 41, 41, 41\n\t"
                     "xxlxor 42, 42, 42\n\t"
                     "xxlxor 43, 43, 43\n\t"
                     "xxlxor 44, 44, 44\n\t"
                     "xxlxor 45, 45, 45\n\t"
                     "xxlxor 46, 46, 46\n\t"
                     "xxlxor 47, 47, 47\n\t"
                     "xxlxor 48, 48, 48\n\t"
                     "xxlxor 49, 49, 49\n\t"
                     "xxlxor 50, 50, 50\n\t"
                     "xxlxor 51, 51, 51\n\t"
                     "xxlxor 52, 52, 52\n\t"
                     "xxlxor 53, 53, 53\n\t"
                     "xxlxor 54, 54, 54\n\t"
                     "xxlxor 55, 55, 55\n\t"
                     "xxlxor 56, 56, 56\n\t"
                     "xxlxor 57, 57, 57\n\t"
                     "xxlxor 58, 58, 58\n\t"
                     "xxlxor 59, 59, 59\n\t"
                     "xxlxor 60, 60, 60\n\t"
                     "xxlxor 61, 61, 61\n\t"
                     "xxlxor 62, 62, 62\n\t"
                     "xxlxor 63, 63, 63\n\t"
                     "mtfsf 0xff, 0\n\t"
                     "mtvscr 0\n\t"
                     :
                     :
                     : "memory");
        asm volatile("mtmsrd %0; isync" : : "r"(saved_msr));
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        if (!context_live(value) || entry == 0)
            return false;

        context_reset_payload(value);

        value->registers[0] = stack_top & ~static_cast<u64>(15);

        asm volatile("mr %0, 2" : "=r"(value->registers[1]));

        // r13 is the ELFv2 thread pointer: leave it zero in kernel contexts.
        value->registers[3]  = entry;
        value->registers[21] = reinterpret_cast<u64>(astia_ppc64_context_start);
        value->registers[22] = 0;

        return true;
    }

    namespace {
        using ppc64::user_image;

        // The bootstrap's C call frame lives below the staged image.
        constexpr usz fork_image_guard_bytes = 128;
    } // namespace

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        return context_prepare_user_start(value, kernel_stack_top, user_stack_top, entry,
                                          fs_base, 0, 0);
    }

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        if (!context_live(value) || kernel_stack_top == 0 || user_stack_top == 0 ||
            entry == 0 || (kernel_stack_top & 15u) != 0 || (user_stack_top & 15u) != 0)
            return false;

        constexpr usz image_bytes = sizeof(user_image);
        const u64     slot = (kernel_stack_top - image_bytes) & ~static_cast<u64>(15);

        auto* image = reinterpret_cast<user_image*>(slot);

        *image = user_image{};

        image->gpr[1] = user_stack_top;
        image->gpr[3] = argument0;
        image->gpr[4] = argument1;
        // ELFv2 global entry: the startup code derives r2 (TOC) from r12.
        image->gpr[12] = entry;
        image->gpr[13] = fs_base;
        image->srr0    = entry;
        image->srr1    = ppc64::user_msr_image;
        image->guard   = ppc64::user_image::guard_value;

        context_reset_payload(value);

        value->registers[0] = kernel_stack_top;

        asm volatile("mr %0, 2" : "=r"(value->registers[1]));

        value->registers[3]  = slot; // r14: image pointer for the bootstrap
        value->registers[21] = reinterpret_cast<u64>(astia_ppc64_user_bootstrap);

        return true;
    }

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        if (!context_live(value) || image == nullptr || kernel_stack_top == 0 ||
            (kernel_stack_top & 15u) != 0)
            return false;

        constexpr usz image_bytes = sizeof(user_image);

        if (kernel_stack_top < image_bytes + fork_image_guard_bytes)
            return false;

        const u64 slot = (kernel_stack_top - image_bytes) & ~static_cast<u64>(15);

        auto* staged = reinterpret_cast<user_image*>(slot);

        *staged = *static_cast<const user_image*>(image->data());

        if (staged->guard != user_image::guard_value)
            return false;

        // fork() returns 0 in the child; every other register is the
        // parent's at its syscall instruction, handed over by caller_image.
        staged->gpr[3] = 0;

        context_reset_payload(value);

        value->registers[0] = kernel_stack_top;

        asm volatile("mr %0, 2" : "=r"(value->registers[1]));

        // r13 is the ELFv2 thread pointer: the bootstrap restores the user's
        // from the image before rfid, so the kernel-side staging value stays
        // zero like a first user entry.
        value->registers[2] = 0;
        value->registers[3] = slot; // r14: image pointer for the bootstrap

        // context_switch restores r14..r31 before branching to the
        // bootstrap.  r14 is the image pointer the bootstrap consumes (it
        // restores the user's r14 from the image), so the parent's callee
        // image travels starting at r15.
        for (u32 index = 1; index < context::saved_gpr_count; ++index) {
            value->registers[3 + index] = staged->gpr[context::saved_gpr_first + index];
        }

        value->registers[21] = reinterpret_cast<u64>(astia_ppc64_user_bootstrap);
        value->registers[22] = staged->cr;
        value->srr0          = staged->srr0;
        value->srr1          = staged->srr1;

        // The kernel is soft-float, so the live FP/vector file is still the
        // parent's user state: snapshot it so the child inherits it (POSIX
        // forks register state, not just memory).
        astia_ppc64_context_snapshot_fp(value);

        return true;
    }

    void context_destroy(context* value) {
        // Fallback for callers without a saved token.  The release itself is
        // atomic, so a concurrent double destroy is still refused; a stale
        // pointer to a recycled slot is indistinguishable here, which is why
        // the token-aware hook above is the ownership path.
        const u64 token = value != nullptr ? value->generation : 0;

        (void) context_slots.destroy(value, token);
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (context_live(value)) {
            // ppc64 has no FS/GS base; the ELFv2 thread pointer is r13.
            value->registers[2] = fs_base;
        }
    }

    void context_activate_fs_base(const context*, syscall_return&) {
        // This port returns through __ppc64_syscall_entry (exception.S), which
        // restores only the registers it saved and never consumes the
        // syscall_return image: syscall_entry_capture/return are still stubs.
        // So neither the exec resume point nor the thread pointer can be
        // installed here today.  context->registers[2] is applied by the next
        // context_switch; until the return image is wired, userspace must
        // establish r13 itself for the image it execs.
    }
} // namespace astia::arch
