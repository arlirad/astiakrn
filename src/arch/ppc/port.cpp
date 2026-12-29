// ppc32 architecture port for the generic kernel graph.
//
// Implements the context, CPU, platform, layout, MMIO and timer contracts on
// Book E (e500).  Translation is the software-managed TLB in tlb.cpp and
// page_map.cpp; interrupts are the decrementer; the console platform lives in
// plat/ppc-e500.
#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/cpu_mask.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/timer.hpp>
#include <astia/arch/tls.hpp>
#include <astia/atomic.hpp>
#include <astia/log.hpp>
#include <astia/mm/heap.hpp>

#include "context.hpp"
#include "cpu.hpp"
#include "exception.hpp"
#include "timer.hpp"
#include "tlb.hpp"
#include "user_image.hpp"

namespace astia::arch {
    extern "C" u8 __stack_top[];

    const char* machine_name() {
        return "powerpc";
    }

    // ppc32 TLS variant I: r13 is the thread pointer and addresses the TCB
    // header, so the static TLS image follows it.  The userspace ABI fixes the
    // header at 16 bytes -- the self pointer the kernel writes at TP followed
    // by the DTV slot, the same header armv7 and aarch64 use -- so the first
    // TLS variable is at TP + 16.
    //
    // Compiler @tprel sequences do not address r13: the ppc32 SysV ABI
    // reserves r2 as their thread pointer, fixed 0x7000 bytes past the first
    // byte of the static TLS block.  User entry therefore also derives r2
    // from r13; see the TLS codegen base in prepare_user_context.
    u64 tls_thread_pointer_offset() {
        return 16;
    }

    namespace platform {
        u32 online_cpu_count() {
            return 1;
        }

        void debug_exit(u32 status) {
            (void) status;

            // ppce500 has no debug-exit device wired into this port; the exit
            // status cannot be reported, so park instead of pretending.  The
            // panic text is still pending in the log buffer at this point,
            // so drain it to the console before parking.
            astia::log::flush();

            cpu::nointerrupts();
            cpu::halt();
        }
    } // namespace platform

    namespace {
        constexpr u32 max_cpus = platform::max_cpu_count;

        /// Per-CPU state the scheduler contract reads.  The e500 port runs on
        /// one CPU in M1; the array keeps the SMP contract shape.
        struct per_cpu {
            volatile u32       interrupt_depth = 0;
            astia::atomic<u32> reschedule_pending{0};
            volatile bool      should_yield     = false;
            u32                kernel_stack_top = 0;
        };

        per_cpu            cpus[max_cpus]{};
        cpu_mask           online_targets;
        astia::atomic<u32> scheduler_online{0};
        u32                current_cpu = 0;

        per_cpu& local() {
            return cpus[current_cpu];
        }

        // Decrementer tick service.  One periodic tick drives the generic
        // timer hook; arm_next_event can shorten the next expiry but the
        // periodic service re-arms on every interrupt.
        constexpr u32 tick_hz = 100;

        /// User MSR policy (cpu.hpp owns it): problem state, translation
        /// space 1 for instruction and data fetches - the space the user TLB1
        /// windows are tagged with - external interrupts enabled so the
        /// decrementer can preempt a user thread, and RI set.  Exception
        /// entry clears MSR[EE], so kernel handlers always run with
        /// interrupts off and never nest.
        u32 user_msr() {
            return ppc::user_msr(ppc::read_msr());
        }

        volatile u64 tick_count          = 0;
        u32          tick_reload         = 0;
        bool         timer_armed         = false;
        bool         user_preempt_logged = false;
        bool         scope_logged        = false;
        timer_hook   tick_hook           = nullptr;

        void decrementer_handler(ppc::exception_frame& frame) {
            tick_count = tick_count + 1;

            ppc::timer::acknowledge(tick_reload);

            const bool from_user = (frame.srr1 & ppc::msr_problem_state) != 0;

            // The vector's C dispatch brackets every handler with
            // interrupt_enter/exit; if that ever stops, in_interrupt()
            // silently lies to the AIO and block layers.  Report it once.
            if (!scope_logged) {
                scope_logged = true;

                if (cpu::in_interrupt())
                    log::context<"sched">::info("timer interrupt scope ok");
                else
                    log::context<"sched">::error("timer outside interrupt scope");
            }

            if (from_user && !user_preempt_logged) {
                user_preempt_logged = true;

                log::context<"sched">::info(
                    "preempted user context tick=%u pid=%u",
                    static_cast<unsigned>(tick_count),
                    static_cast<unsigned>(ppc::tlb::current_pid()));
            }

            if (tick_hook != nullptr)
                tick_hook(from_user);
        }

        /// Convert a timebase delta to nanoseconds without overflowing the
        /// 64-bit intermediate: split the delta into whole seconds first.
        u64 delta_to_ns(u64 ticks, u32 frequency) {
            if (frequency == 0)
                return 0;

            const u64 seconds     = ticks / frequency;
            const u64 remainder   = ticks % frequency;
            const u64 nanoseconds = 1000000000ull;

            return seconds * nanoseconds + (remainder * nanoseconds) / frequency;
        }
    } // namespace

    bool init_scheduler() {
        per_cpu& self = local();

        // Before the first thread switch a trap has no thread stack to
        // switch to; the boot stack is the one this CPU already runs on.
        ppc::write_spr<ppc::spr_sprg3>(reinterpret_cast<u32>(&__stack_top));

        self.interrupt_depth = 0;

        self.reschedule_pending.store(0, memory_order::release);

        self.should_yield     = false;
        self.kernel_stack_top = 0;

        scheduler_online.store(1, memory_order::release);

        return true;
    }

    // ---- Context ---------------------------------------------------------

    namespace {
        constexpr u32 context_pool_size = 8;

        context context_pool[context_pool_size]{};
        bool    context_pool_used[context_pool_size]{};
    } // namespace

    extern "C" void astia_ppc_context_bootstrap();
    extern "C" void astia_ppc_user_bootstrap();
    extern "C" void astia_ppc_user_fork_bootstrap();

    context* context_create() {
        if (mm::heap::ready()) {
            if (context* value = new context{})
                return value;
        }

        for (u32 index = 0; index < context_pool_size; ++index) {
            if (!context_pool_used[index]) {
                context_pool_used[index] = true;
                context_pool[index]      = context{};

                return &context_pool[index];
            }
        }

        return nullptr;
    }

    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument) {
        // The bootstrap calls the C start hook, so it is a caller and the
        // callee's prologue owns [sp, sp + kernel_linkage_bytes): enter below
        // the top, never at it.
        if (value == nullptr || stack_top < kernel_linkage_bytes || entry == 0 ||
            (stack_top & 15u) != 0)
            return false;

        *value = context{};

        const u32 entry_sp = kernel_entry_stack_pointer(static_cast<u32>(stack_top));

        auto* linkage = reinterpret_cast<u32*>(static_cast<usz>(entry_sp));

        linkage[0] = 0; // Terminate the back chain.
        linkage[1] = 0;
        linkage[2] = 0;
        linkage[3] = 0;

        value->gpr[0] = static_cast<u32>(entry);
        value->gpr[1] = static_cast<u32>(argument);
        value->sp     = entry_sp;
        value->lr     = reinterpret_cast<u32>(&astia_ppc_context_bootstrap);
        value->msr    = ppc::read_msr() & ~ppc::msr_external_interrupt;

        return true;
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        return context_prepare_kernel_entry(value, stack_top, entry, 0);
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->tls = static_cast<u32>(fs_base);
    }

    namespace {
        /// The ppc32 SysV TLS ABI reserves r2 as the compiler's thread pointer
        /// and fixes it 0x7000 bytes past the first byte of the static TLS
        /// block (glibc's TLS_TCB_OFFSET).  Astia's thread pointer is r13,
        /// which addresses the TCB header with the image at
        /// r13 + tls_thread_pointer_offset(), so user code needs
        /// r2 = r13 + 0x7000 + that offset.  r2 is reserved by the ABI for
        /// exactly this use, so the alias costs no general-purpose register;
        /// the e500 EABI has no TOC pointer to preserve either.
        constexpr u32 tls_codegen_offset = 0x7000;

        u32 tls_codegen_base(u64 thread_pointer) {
            return thread_pointer == 0
                       ? 0
                       : static_cast<u32>(thread_pointer + tls_codegen_offset +
                                          tls_thread_pointer_offset());
        }
    } // namespace

    void context_activate_fs_base(const context* value, syscall_return& image) {
        if (value == nullptr)
            return;

        // The syscall return restores r13 and r2 from the trap frame, not
        // from the live registers, so hand the new thread pointer and the
        // compiler TLS base derived from it to the return image.
        image.set_thread_pointer(value->tls);
        image.set_tls_base(tls_codegen_base(value->tls));
    }

    namespace {
        /// Shared user-entry context builder.  `called_entry` is true for a new
        /// thread, whose entry is entered like a called function, and false for
        /// a process entry point, which receives the startup vector at SP.
        bool prepare_user_context(context* value, u64 kernel_stack_top,
                                  u64 user_stack_top, u64 entry, u64 fs_base,
                                  u64 argument0, u64 argument1, bool called_entry) {
            if (value == nullptr || kernel_stack_top == 0 || user_stack_top == 0 ||
                entry == 0 || (kernel_stack_top & 15u) != 0 ||
                (user_stack_top & 15u) != 0)
                return false;

            *value = context{};

            // The bootstrap in context.S consumes these before rfi.
            value->gpr[0] = static_cast<u32>(entry);
            // A thread entry is entered as a called function: the 8-byte
            // linkage area above its first frame lives at [top-16, top), so
            // enter one 16-byte slot below the top and let the bootstrap
            // terminate it.  A process entry point keeps SP at the startup
            // vector.
            value->gpr[1] =
                static_cast<u32>(called_entry ? user_stack_top - 16 : user_stack_top);
            value->gpr[2] = static_cast<u32>(argument0);
            value->gpr[3] = static_cast<u32>(argument1);
            value->gpr[4] = user_msr();
            value->gpr[5] = called_entry ? 1u : 0u; // Zero the linkage area.

            value->sp  = static_cast<u32>(kernel_stack_top);
            value->lr  = reinterpret_cast<u32>(&astia_ppc_user_bootstrap);
            value->tls = static_cast<u32>(fs_base);
            // The bootstrap enters user mode with this r2: compiler TLS code
            // addresses r2, while the kernel's thread pointer stays in r13.
            value->toc = tls_codegen_base(fs_base);
            // The switch itself stays masked; the user image's EE bit is in
            // SRR1.
            value->msr = ppc::read_msr() & ~ppc::msr_external_interrupt;

            return true;
        }
    } // namespace

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        return prepare_user_context(value, kernel_stack_top, user_stack_top, entry,
                                    fs_base, 0, 0, false);
    }

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        return prepare_user_context(value, kernel_stack_top, user_stack_top, entry,
                                    fs_base, argument0, argument1, true);
    }

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        // The rfi state and argument registers staged on the child kernel
        // stack; consumed by astia_ppc_user_fork_bootstrap (context.S).
        struct fork_frame {
            u32 srr0;
            u32 srr1;
            u32 sp;
            u32 lr;
            u32 r4;
            u32 r5;
            u32 r6;
            u32 r7;
            u32 r8;
            u32 context; ///< FPR image the bootstrap installs when srr1 has FP.
            u32 pad[2];
        };

        // Pinned against the FORK_* constants in src/arch/ppc/context.S,
        // which loads these words off the child's kernel stack in this order
        // (SRR0 before SRR1, then r4..r8, LR, SP and the FP context pointer).
        // A reorder here would rfi into the wrong NIP/MSR pair.
        static_assert(sizeof(fork_frame) == 48);
        static_assert(__builtin_offsetof(fork_frame, srr0) == 0);     // FORK_SRR0
        static_assert(__builtin_offsetof(fork_frame, srr1) == 4);     // FORK_SRR1
        static_assert(__builtin_offsetof(fork_frame, sp) == 8);       // FORK_SP
        static_assert(__builtin_offsetof(fork_frame, lr) == 12);      // FORK_LR
        static_assert(__builtin_offsetof(fork_frame, r4) == 16);      // FORK_R4
        static_assert(__builtin_offsetof(fork_frame, r5) == 20);      // FORK_R5
        static_assert(__builtin_offsetof(fork_frame, r6) == 24);      // FORK_R6
        static_assert(__builtin_offsetof(fork_frame, r7) == 28);      // FORK_R7
        static_assert(__builtin_offsetof(fork_frame, r8) == 32);      // FORK_R8
        static_assert(__builtin_offsetof(fork_frame, context) == 36); // FORK_CONTEXT

        if (value == nullptr || image == nullptr || kernel_stack_top == 0 ||
            kernel_stack_top < sizeof(fork_frame) || (kernel_stack_top & 15u) != 0)
            return false;

        const auto& in = *static_cast<const ppc::user_image*>(image->data());

        auto* frame = reinterpret_cast<fork_frame*>(static_cast<usz>(kernel_stack_top) -
                                                    sizeof(fork_frame));

        frame->srr0 = in.srr0;
        frame->srr1 = in.srr1;
        frame->sp   = in.sp;
        frame->lr   = in.lr;

        // gpr[0] is the fork() return value: the child must read 0.  The
        // remaining argument registers are the parent's entry values, which
        // the parent's own return path restores as well.
        frame->r4      = in.gpr[1];
        frame->r5      = in.gpr[2];
        frame->r6      = in.gpr[3];
        frame->r7      = in.gpr[4];
        frame->r8      = in.gpr[5];
        frame->context = static_cast<u32>(reinterpret_cast<usz>(value));

        *value = context{};

        // context_switch restores r14..r31 from gpr[]; staging the parent's
        // callee-saved image here leaves the bootstrap with only r0/r1/r3 to
        // touch before rfi.
        for (u32 index = 0; index < 18; ++index) {
            value->gpr[index] = in.callee[index];
        }

        // The child resumes as if fork() returned in it, so it inherits the
        // parent's FPR file.  The helper guards on MSR[FP] in the saved user
        // image and enables FP only around the stores: on e500v2 (no classic
        // FPR facility) the guard is never true, so no FP instruction runs.
        astia_ppc_context_snapshot_fp(value, in.srr1);

        value->sp  = static_cast<u32>(reinterpret_cast<usz>(frame));
        value->lr  = reinterpret_cast<u32>(&astia_ppc_user_fork_bootstrap);
        value->cr  = in.cr;
        value->msr = ppc::read_msr() & ~ppc::msr_external_interrupt;

        // r13 is the thread pointer and callee-saved: the C dispatcher has
        // not touched the caller's, so read it live.  It names the exact
        // thread that called fork, not just its process's main TLS.
        u32 thread_pointer = 0;

        asm volatile("mr %0, 13" : "=r"(thread_pointer));

        value->tls = thread_pointer;
        // The child's first kernel entry is the fork bootstrap, which does
        // not call C: r2 can already carry the compiler's TLS base so the
        // child's __thread code works before it ever returns to user.
        value->toc = tls_codegen_base(thread_pointer);

        return true;
    }

    void context_destroy(context* value) {
        for (u32 index = 0; index < context_pool_size; ++index) {
            if (&context_pool[index] == value) {
                context_pool_used[index] = false;
                context_pool[index]      = context{};

                return;
            }
        }

        delete value;
    }

    // ---- User images -----------------------------------------------------

    namespace {
        static_assert(sizeof(ppc::user_image) <= max_user_context_bytes);
        static_assert(sizeof(ppc::user_image) == syscall_return::bytes);
    } // namespace

    usz user_context_bytes() {
        return sizeof(ppc::user_image);
    }

    u64 user_context::stack_pointer() const noexcept {
        return static_cast<const ppc::user_image*>(data())->sp;
    }

    u64 user_resume_flags() {
        // rfi image for a user resume point: same MSR policy as first entry.
        return user_msr();
    }

    user_context caller_image(const syscall_return& image, u64 r3, u64 r4, u64 r5, u64 r6,
                              u64 r7, u64 r8, u64 fs_base) {
        (void) fs_base;

        user_context result;

        auto& out = *static_cast<ppc::user_image*>(result.data());

        out.mode   = image.raw_.mode;
        out.gpr[0] = static_cast<u32>(r3);
        out.gpr[1] = static_cast<u32>(r4);
        out.gpr[2] = static_cast<u32>(r5);
        out.gpr[3] = static_cast<u32>(r6);
        out.gpr[4] = static_cast<u32>(r7);
        out.gpr[5] = static_cast<u32>(r8);
        out.srr0   = image.raw_.srr0;
        out.srr1   = image.raw_.srr1;
        out.sp     = image.raw_.sp;

        for (u32 index = 0; index < 18; ++index) {
            out.callee[index] = image.raw_.callee[index];
        }

        out.lr     = image.raw_.lr;
        out.cr     = image.raw_.cr;
        out.tp     = image.raw_.tp;
        out.resume = image.raw_.resume;

        return result;
    }

    // ---- Layout ----------------------------------------------------------

    // ppc32 runs a unified 32-bit effective-address space: kernel and user
    // share the range and are separated by translation space/PID, not by a
    // canonical split.  The kernel image is linked at 0x01000000 and the
    // supervisor TLB1 windows identity-map the low 128 MiB RAM policy.
    const u64 kernel_base      = 0;
    const u64 direct_map_base  = kernel_base;
    const u64 image_base       = 0x01000000ull;
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = 0x08000000ull;

    bool direct_map_contains(u64 physical, u64 size) {
        if (!direct_map_range_fits(physical, size, direct_map_limit))
            return false;

        if (size == 0)
            return true;

        // The boot stage leaves the generic heap hole out of the initial
        // TS=1 identity map and fills it later with page_map/TLB1 entries.
        // Walk the live TLB1 registry so sparse coverage is reported exactly.
        u64 cursor    = physical;
        u64 remaining = size;

        while (remaining != 0) {
            ppc::tlb::mapping mapping{};

            if (!ppc::tlb::lookup(cursor, mapping) || mapping.device ||
                mapping.effective != mapping.physical)
                return false;

            const u64 offset = cursor - mapping.effective;

            if (offset >= mapping.size)
                return false;

            const u64 available = mapping.size - offset;
            const u64 chunk     = available < remaining ? available : remaining;

            cursor += chunk;
            remaining -= chunk;
        }

        return true;
    }

    // ---- MMIO ------------------------------------------------------------

    namespace {
        constexpr usz max_mmio_reservations = 64;
        constexpr u64 page_bytes            = 4096;

        struct mmio_reservation {
            u64  base            = 0;
            u64  size            = 0;
            u64  virtual_address = 0;
            bool used            = false;
        };

        mmio_reservation reservations[max_mmio_reservations]{};

        bool ranges_overlap(u64 first, u64 first_size, u64 second, u64 second_size) {
            return first < second + second_size && second < first + first_size;
        }
    } // namespace

    mmio_window_bounds mmio_window() {
        return {0, 0};
    }

    mmio_window_bounds pci_high_window() {
        return {0, 0};
    }

    bool write_combining_supported() {
        return false;
    }

    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes) {
        for (const mmio_reservation& reservation : reservations) {
            if (reservation.used &&
                ranges_overlap(base, mapped_bytes, reservation.base, reservation.size))
                return mmio_conflict_status::generic_owned;
        }

        return mmio_conflict_status::absent;
    }

    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address) {
        if (mapped_bytes == 0 || (base & (page_bytes - 1)) != 0 ||
            (mapped_bytes & (page_bytes - 1)) != 0)
            return mmio_reserve_result::invalid;

        for (const mmio_reservation& reservation : reservations) {
            if (reservation.used &&
                ranges_overlap(base, mapped_bytes, reservation.base, reservation.size))
                return mmio_reserve_result::busy;
        }

        for (mmio_reservation& reservation : reservations) {
            if (!reservation.used) {
                reservation = {base, mapped_bytes, virtual_address, true};

                return mmio_reserve_result::ok;
            }
        }

        return mmio_reserve_result::full;
    }

    bool mmio_release_generic(u64 virtual_address, u64 mapped_bytes) {
        for (mmio_reservation& reservation : reservations) {
            if (reservation.used && reservation.virtual_address == virtual_address &&
                reservation.size == mapped_bytes) {
                reservation = {};

                return true;
            }
        }

        return false;
    }

    bool pci_mmio_map(u64 physical, u64 size, bool, pci_mmio_mapping& mapping) {
        if (size == 0 || (physical & (page_bytes - 1)) != 0 ||
            (size & (page_bytes - 1)) != 0)
            return false;

        page_map* map = kernel_page_map();

        if (map == nullptr || !map->valid())
            return false;

        for (u64 address = physical; address < physical + size; address += page_bytes) {
            if (!map->map_4k(address, address, mmio_device_page_flags()))
                return false;
        }

        mapping = {physical, physical, physical, size};

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        page_map* map = kernel_page_map();
        if (map == nullptr)
            return;

        for (u64 address = virtual_address; address < virtual_address + size;
             address += page_bytes) {
            (void) map->unmap(address);
        }
    }

    // ---- CPU -------------------------------------------------------------

    void cpu::halt() {
        // e500 wait state when interrupts can wake us: MSR[WE] makes `wait`
        // sleep the core until an interrupt is taken, instead of burning host
        // CPU in a nop loop (which also made CPU% meaningless under QEMU).
        // Without MSR[EE] nothing but a reset could wake it, so stay in the
        // spin loop there (e.g. the panic path).
        const u32 msr = ppc::read_msr();

        if ((msr & ppc::msr_external_interrupt) != 0) {
            asm volatile("mtmsr %0" : : "r"(msr | ppc::msr_wait));
            asm volatile("isync");
            asm volatile("wait");
            asm volatile("mtmsr %0" : : "r"(msr));
            asm volatile("isync");

            return;
        }

        while (true) {
            asm volatile("nop");
        }
    }

    void cpu::interrupts() {
        ppc::timer::enable_external_interrupt();
    }

    void cpu::nointerrupts() {
        ppc::timer::disable_external_interrupt();
    }

    void cpu::flush_write_combining() noexcept {
        asm volatile("msync" : : : "memory");
    }

    void cpu::store_fence() noexcept {
        asm volatile("msync" : : : "memory");
    }

    void cpu::full_fence() noexcept {
        asm volatile("msync" : : : "memory");
    }

    bool cpu::check_interrupts() {
        return (ppc::read_msr() & ppc::msr_external_interrupt) != 0;
    }

    void cpu::set_kernel_stack(u64 stack_top) {
        local().kernel_stack_top = static_cast<u32>(stack_top);

        // SPRG3 is the trap path's stack top: the scheduler is the only
        // writer, and a hardware SPR avoids a memory round-trip in the vector.
        ppc::write_spr<ppc::spr_sprg3>(static_cast<u32>(stack_top));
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
        online_targets.set(cpu_index);
    }

    void cpu::note_offline(u32 cpu_index) {
        online_targets.clear(cpu_index);
    }

    void cpu::request_local_reschedule() {
        local().reschedule_pending.store(1, memory_order::release);
    }

    bool cpu::consume_reschedule() {
        return local().reschedule_pending.exchange(0, memory_order::acq_rel) != 0;
    }

    u32 cpu::current_index() {
        return current_cpu;
    }

    // ---- Interrupts ------------------------------------------------------

    bool init_interrupts() {
        if (timer_armed)
            return true;

        const u32 frequency = ppc::timer::frequency();
        if (frequency == 0)
            return false;

        ppc::install_vectors();
        ppc::set_handler(static_cast<u32>(ppc::exception_number::decrementer),
                         decrementer_handler);

        tick_reload = frequency / tick_hz;
        if (tick_reload == 0)
            return false;

        ppc::timer::acknowledge(tick_reload);
        ppc::timer::enable_decrementer();

        timer_armed = true;

        return true;
    }

    void load_interrupts() {
        ppc::timer::enable_external_interrupt();
    }

    u64 breakpoint_hits() {
        return 0;
    }

    // ---- Timer -----------------------------------------------------------

    u64 timer_ticks() {
        return tick_count;
    }

    u32 timer_hz() {
        return timer_armed ? tick_hz : 0;
    }

    u64 timer_ns() {
        const u32 frequency = ppc::timer::frequency();

        return delta_to_ns(ppc::timer::timebase(), frequency);
    }

    u32 timer_resolution_ns() {
        const u32 frequency = ppc::timer::frequency();
        if (frequency == 0)
            return 0;

        return (1000000000u + frequency - 1) / frequency;
    }

    void arm_next_event(u64 deadline_ns) {
        if (!timer_armed || deadline_ns == 0)
            return;

        const u64 now = timer_ns();

        if (deadline_ns <= now) {
            ppc::timer::set_decrementer(1);

            return;
        }

        const u32 frequency = ppc::timer::frequency();
        const u64 delta_ns  = deadline_ns - now;
        const u64 whole     = delta_ns / 1000000000ull;
        const u64 fraction  = delta_ns % 1000000000ull;
        const u64 delta_ticks =
            whole * frequency + (fraction * frequency) / 1000000000ull;

        const u32 current = ppc::timer::decrementer();
        const u32 wanted  = delta_ticks == 0              ? 1
                            : delta_ticks > 0x7fffffffull ? 0x7fffffffu
                                                          : static_cast<u32>(delta_ticks);

        if (current == 0 || wanted < current)
            ppc::timer::set_decrementer(wanted);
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
} // namespace astia::arch

namespace astia::arch {
    extern "C" void astia_ppc_context_start(void (*function)(void*), void* argument) {
        if (function != nullptr)
            function(argument);
    }

    extern "C" void astia_ppc_context_returned() {
        cpu::halt();
    }
} // namespace astia::arch
