// SPARC V8 architecture port for the generic kernel graph.
//
// Implements the context, CPU, interrupt-state and timer-hook contract on top
// of the early-boot pieces (start.S, trap.S, window.S, mmu.cpp).  The generic
// trap router is not wired yet: the stage dispatcher still owns trap entry,
// and init_interrupts() reports that honestly instead of pretending.
#include "port.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/cpu_mask.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/timer.hpp>
#include <astia/arch/tls.hpp>
#include <astia/atomic.hpp>
#include <astia/core/timer.hpp>
#include <astia/dev/uart_platform.hpp>
#include <astia/mm/heap.hpp>

#include "../../core/panic.hpp"
#include "../../sys/aio.hpp"
#include "board.hpp"
#include "context.hpp"
#include "cpu.hpp"
#include "intc.hpp"
#include "mmu.hpp"
#include "power.hpp"
#include "timer_source.hpp"

extern "C" char         trap_stack[];
extern "C" char         trap_stack_top[];
extern "C" unsigned int astia_sparc_trap_stack_top;
extern "C" unsigned int trap_nest_depth;

namespace {
    /// The static boot trap stack can be claimed once: the context running on
    /// it must never release it through the heap.
    bool boot_trap_stack_claimed = false;

    /// Top of the slice the trap path starts at for a given nesting depth.
    /// context.S derives the same value in assembly; the field stored in the
    /// context is only a diagnostic snapshot.
    astia::u32 trap_stack_top_for(astia::u32 base, astia::u32 depth) {
        return base +
               (astia::arch::trap_max_nest - depth) * astia::arch::trap_slice_bytes;
    }
} // namespace
#include "timer.hpp"

namespace astia::arch {
    const char* machine_name() {
        return "sparc";
    }

    // The SPARC thread pointer lives in %g7 and the SPARC ABI places it just
    // past the static TLS image: the TCB follows the image and every TLS
    // access is a negative offset from %g7 (the compiler emits
    // `%g7 + offset - tls_size`).  The shared TLS hook models that as a zero
    // lead, so the weak default delta puts the thread pointer at the image
    // end (variant II shape) instead of at the image start.
    u64 tls_thread_pointer_offset() {
        return 0;
    }

    // Identity-mapped 32-bit address space: the direct map starts at zero and
    // covers the RAM the SRMMU identity map installed at boot.  The image is
    // linked at 0x4000 (the OpenBIOS client entry).
    const u64 kernel_base      = 0;
    const u64 direct_map_base  = kernel_base;
    const u64 image_base       = 0x4000;
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = 0x08000000;

    bool direct_map_contains(u64 physical, u64 size) {
        return direct_map_range_fits(physical, size, direct_map_limit);
    }

    mmio_window_bounds mmio_window() {
        return {0, 0x80000000};
    }

    // No PCI host on sun4m: no high BAR window exists.
    mmio_window_bounds pci_high_window() {
        return {0, 0};
    }

    bool write_combining_supported() {
        return false;
    }

    bool pci_mmio_map(u64 physical, u64 size, bool, pci_mmio_mapping& mapping) {
        if (size == 0 || (physical & 0xfffu) != 0 || (size & 0xfffu) != 0)
            return false;

        page_map* map = kernel_page_map();

        if (map == nullptr || !map->valid())
            return false;

        for (u64 address = physical; address < physical + size; address += 4096) {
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
             address += 4096) {
            (void) map->unmap(address);
        }
    }

    namespace {
        namespace sun4m     = astia::plat::sparc_sun4m;
        namespace sparc_cpu = astia::arch::sparc::cpu;

        constexpr u32 max_cpus          = astia::arch::platform::max_cpu_count;
        constexpr u32 context_pool_size = 4;

        context context_pool[context_pool_size]{};
        bool    context_pool_used[context_pool_size]{};

        /// Every live heap context, exactly.  A heap address is not a context
        /// just because it lies in the heap window.
        astia::arch::sparc::context_registry heap_contexts;

        /// The registry serializes itself with an interrupt-safe lock, so no
        /// outer guard is needed here (and a caller that already holds one,
        /// like thread destruction, nests harmlessly).
        void register_heap_context(context* value) {
            heap_contexts.push(value, value->registry);
        }

        void unregister_heap_context(context* value) {
            heap_contexts.remove(value->registry);
        }

        /// Zero a context in place.  Never assign a `context{}` temporary:
        /// the context carries a whole register ring plus the spill area, and
        /// a temporary of that size overflows the boot stack (it is only
        /// 32 KiB in the sun4m linker layout) into the .bss objects placed
        /// below it.
        void clear_context(context* value) {
            auto* bytes = reinterpret_cast<u8*>(value);

            for (usz offset = 0; offset < sizeof(context); ++offset) {
                bytes[offset] = 0;
            }
        }

        /// Per-CPU scheduler state.  SPARC V8 has no per-CPU register the
        /// kernel owns yet (SMP is out of scope), so the boot CPU is index 0.
        struct per_cpu {
            volatile u32       interrupt_depth = 0;
            astia::atomic<u32> reschedule_pending{0};
            volatile bool      should_yield     = false;
            u32                mask_depth       = 0;
            u32                saved_pil        = 0;
            u64                kernel_stack_top = 0;
        };

        per_cpu            cpus[max_cpus]{};
        ipi_targets        online_targets;
        astia::atomic<u32> online_cpu_total{1};
        timer_hook         tick_hook = nullptr;

        per_cpu& local() {
            return cpus[0];
        }

        u32 read_pil() {
            return sparc_cpu::read_psr() & sparc_cpu::psr_pil_mask;
        }

        void write_pil(u32 pil) {
            u32 psr = sparc_cpu::read_psr();

            sparc_cpu::write_psr((psr & ~sparc_cpu::psr_pil_mask) |
                                 (pil & sparc_cpu::psr_pil_mask));
        }

        /// Whether `value` is a live context this port owns: a used slot of
        /// the static pool, or a heap context present in the registry.  The
        /// pointer is classified by address before any of its fields are
        /// read, so a stale or wild value is rejected instead of
        /// dereferenced.  An arbitrary address inside the heap window is not
        /// a context.
        bool context_is_owned(context* value) {
            return astia::arch::sparc::context_is_owned(
                value, context_pool, context_pool_used, context_pool_size, heap_contexts);
        }
    } // namespace

    namespace platform {
        u32 online_cpu_count() {
            return online_cpu_total.load(memory_order::acquire);
        }
    } // namespace platform

    bool init_scheduler() {
        per_cpu& self = local();

        self.interrupt_depth = 0;

        self.reschedule_pending.store(0, memory_order::release);

        self.should_yield     = false;
        self.kernel_stack_top = 0;

        return true;
    }

    extern "C" void astia_sparc_context_entry();
    extern "C" void astia_sparc_user_entry();
    extern "C" void astia_sparc_user_fork_entry();
    extern "C" void astia_sparc_capture_ring(context* value);

    /// The spill LIFO of the running ring (window.S).  context.S keeps it in
    /// step with the live ring; the fork capture copies it.
    extern "C" spill_slot* active_spill_state;

    context* context_create() {
        // The static pool serves early boot, before the heap exists.
        if (mm::heap::ready()) {
            context* value = new context;
            if (value != nullptr) {
                clear_context(value);

                const u32 static_top =
                    static_cast<u32>(reinterpret_cast<usz>(trap_stack_top));

                if (!boot_trap_stack_claimed &&
                    astia_sparc_trap_stack_top == static_top) {
                    // The boot thread is running on the static stack right
                    // now: it keeps it, and no context may free it.  The base
                    // is the .bss allocation, never derived from the live top.
                    boot_trap_stack_claimed = true;
                    value->trap_stack_base =
                        static_cast<u32>(reinterpret_cast<usz>(trap_stack));
                    value->trap_stack_top =
                        trap_stack_top_for(value->trap_stack_base, value->trap_depth);
                    value->trap_stack_owned = 0;

                    register_heap_context(value);

                    return value;
                }

                auto stack = mm::heap::alloc(trap_slice_bytes * trap_max_nest);
                if (!stack) {
                    delete value;

                    return nullptr;
                }

                value->trap_stack_base =
                    static_cast<u32>(reinterpret_cast<usz>(stack.value));
                value->trap_stack_top =
                    trap_stack_top_for(value->trap_stack_base, value->trap_depth);
                value->trap_stack_owned = 1;

                register_heap_context(value);

                return value;
            }
        }

        for (u32 index = 0; index < context_pool_size; ++index) {
            if (!context_pool_used[index]) {
                context_pool_used[index] = true;

                clear_context(&context_pool[index]);

                // Pre-heap contexts run one at a time and share the boot
                // trap stack; context.S migrates the live state into the
                // first switched-out context.  It is never heap-owned.
                boot_trap_stack_claimed = true;
                context_pool[index].trap_stack_base =
                    static_cast<u32>(reinterpret_cast<usz>(trap_stack));
                context_pool[index].trap_stack_top = trap_stack_top_for(
                    context_pool[index].trap_stack_base, context_pool[index].trap_depth);
                context_pool[index].trap_stack_owned = 0;

                return &context_pool[index];
            }
        }

        return nullptr;
    }

    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument) {
        if (value == nullptr || stack_top == 0 || entry == 0 || (stack_top & 7u) != 0)
            return false;

        const u32 trap_stack_owned = value->trap_stack_owned;
        const u32 trap_stack_base  = value->trap_stack_base;

        // A live heap context stays registered across the reset below.
        const astia::arch::sparc::context_registry_link registry = value->registry;

        clear_context(value);

        value->trap_stack_owned = trap_stack_owned;
        value->trap_stack_base  = trap_stack_base;
        value->trap_stack_top   = trap_stack_top_for(trap_stack_base, 0);
        value->registry         = registry;

        const u32 trampoline = reinterpret_cast<u32>(&astia_sparc_context_entry);

        value->psr = sparc_cpu::read_psr();
        value->sp  = static_cast<u32>(stack_top);
        // context_switch returns through `jmp %o7 + 8`, the ordinary call
        // convention: point it one instruction before the trampoline.
        value->o7   = trampoline - 8;
        value->i[0] = static_cast<u32>(entry);
        value->i[1] = static_cast<u32>(argument);

        return true;
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        return context_prepare_kernel_entry(value, stack_top, entry, 0);
    }

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        return context_prepare_user_start(value, kernel_stack_top, user_stack_top, entry,
                                          fs_base, 0, 0);
    }

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        if (value == nullptr || kernel_stack_top == 0 || user_stack_top == 0 ||
            entry == 0 || (user_stack_top & 7u) != 0)
            return false;

        const u32 trap_stack_owned = value->trap_stack_owned;
        const u32 trap_stack_base  = value->trap_stack_base;

        // A live heap context stays registered across the reset below.
        const astia::arch::sparc::context_registry_link registry = value->registry;

        clear_context(value);

        value->trap_stack_owned = trap_stack_owned;
        value->trap_stack_base  = trap_stack_base;
        value->trap_stack_top   = trap_stack_top_for(trap_stack_base, 0);
        value->registry         = registry;

        // The user window is two above the invalid one, so RETT into it is
        // always a valid restore.
        const u32 wim     = sparc_cpu::read_wim();
        u32       invalid = 7;

        for (u32 window = 0; window < 8; ++window) {
            if ((wim & (1u << window)) != 0) {
                invalid = window;

                break;
            }
        }

        const u32 user_window = (invalid + 2) & 7;

        u32 psr = sparc_cpu::read_psr();

        psr &= ~sparc_cpu::psr_pil_mask;
        psr &= ~0x40u;   // PS = 0: RETT returns to user mode.
        psr &= ~0x20u;   // ET = 0: the user trampoline RETTs with traps off.
        psr &= ~0x1000u; // EF = 0: no FPU context ownership yet.
        psr = (psr & ~0x1fu) | ((user_window + 7) & 7u);

        const u32 trampoline = reinterpret_cast<u32>(&astia_sparc_user_entry);

        value->psr  = psr;
        value->sp   = static_cast<u32>(kernel_stack_top);
        value->o7   = trampoline - 8;
        value->l[0] = static_cast<u32>(entry);
        value->i[0] = static_cast<u32>(argument0);
        value->i[1] = static_cast<u32>(argument1);
        value->i[6] = static_cast<u32>(user_stack_top);
        value->tp   = static_cast<u32>(fs_base);

        return true;
    }

    // Trap frame offsets (trap.S): the fork child re-enters the ring-3 return
    // tail through a synthesized frame, so it resumes exactly like the parent
    // returning from the fork syscall, with the parent's trap-entry ring.
    namespace {
        constexpr u32 frame_psr   = 0x1c;
        constexpr u32 frame_pc    = 0x24;
        constexpr u32 frame_npc   = 0x28;
        constexpr u32 frame_o     = 0x38; // %o0-%o5, then %i6/%i7 at 0x88/0x8c
        constexpr u32 frame_words = trap_frame_bytes / sizeof(u32);
        constexpr u32 frame_so0   = frame_o / sizeof(u32);
        constexpr u32 frame_psr_s = frame_psr / sizeof(u32);
        constexpr u32 frame_pc_s  = frame_pc / sizeof(u32);
        constexpr u32 frame_npc_s = frame_npc / sizeof(u32);
    } // namespace

    // Snapshot the live FPU file into a context (context.S).  Fork uses it to
    // give the child the parent's image: clear_context() zeroes the field.
    extern "C" void astia_sparc_fpu_capture(context* value);

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        if (value == nullptr || image == nullptr || kernel_stack_top == 0 ||
            (kernel_stack_top & 7u) != 0)
            return false;

        // The child resumes on the same FPU file the parent was using, so it
        // must inherit that image: clear_context() below zeroes it.

        const u32 trap_stack_owned = value->trap_stack_owned;
        const u32 trap_stack_base  = value->trap_stack_base;

        // A live heap context stays registered across the reset below.
        const astia::arch::sparc::context_registry_link registry = value->registry;

        clear_context(value);

        value->trap_stack_owned = trap_stack_owned;
        value->trap_stack_base  = trap_stack_base;
        value->trap_stack_top   = trap_stack_top_for(trap_stack_base, 0);
        value->registry         = registry;

        const auto& in = *static_cast<const user_image*>(image->data());

        // The TA that produced this image is the innermost active trap; its
        // frame keeps the entry state, and trap.S recorded the full ring
        // snapshot right above it.
        if (trap_nest_depth == 0)
            return false;

        auto* parent_frame = reinterpret_cast<u32*>(static_cast<usz>(
            trap_frame_for(astia_sparc_trap_stack_top, trap_nest_depth - 1)));

        if (parent_frame[frame_pc_s] != static_cast<u32>(in.pc) ||
            parent_frame[frame_npc_s] != static_cast<u32>(in.npc))
            return false;

        const u32* snapshot = parent_frame + frame_words;

        // Snapshot the live register ring and spill LIFO.  Only the LIFO is
        // kept from it: the ring itself comes from the entry snapshot, which
        // is exactly the state the return path unwinds.
        astia_sparc_capture_ring(value);

        // Rebuild the ring and rewind the LIFO to the entry depths.  The
        // dispatch only pushes above them, so every image below is intact
        // and the child can replay the parent's return path verbatim.
        for (u32 window = 0; window < 8; ++window) {
            const u32 depth = snapshot[trap_snapshot_depth + window];

            if (value->spill[window].depth < depth)
                return false;

            for (u32 word = 0; word < 16; ++word) {
                value->ring[window][word] = snapshot[window * 16 + word];
            }

            value->spill[window].depth = depth;
        }

        value->wim        = snapshot[trap_snapshot_wim];
        value->ring_saved = 1;
        value->tp         = static_cast<u32>(in.tp);
        value->sp         = static_cast<u32>(kernel_stack_top);
        value->o7         = reinterpret_cast<u32>(&astia_sparc_user_fork_entry) - 8;

        // Resume in the trap window the image was taken in, with device
        // interrupts masked until the tail RETTs into user mode.
        value->psr = (value->psr & ~0x1fu & ~0xf00u) |
                     (parent_frame[frame_psr_s] & 0x1fu) | 0xf00u;

        // The child's frame is the TA frame: it carries the interrupted
        // window image, %y, %g7 and the entry PSR.  Only the fork result and
        // the resume point differ.  It sits at the top of the child's level-0
        // slice.
        auto* frame = reinterpret_cast<u32*>(
            static_cast<usz>(trap_frame_for(trap_stack_top_for(trap_stack_base, 0), 0)));

        for (u32 word = 0; word < frame_words; ++word) {
            frame[word] = parent_frame[word];
        }

        // The image is the caller at syscall time; the child returns from the
        // TA, so advance exactly like the ordinary return path does (a TA in
        // a branch delay slot resumes at the branch target).  The return tail
        // installs a ring-3 TA frame verbatim, without advancing it again.
        u32 resume_pc  = static_cast<u32>(in.pc);
        u32 resume_npc = static_cast<u32>(in.npc);

        if (resume_npc == resume_pc + 4) {
            resume_pc += 4;
            resume_npc += 4;
        }
        else {
            resume_pc = resume_npc;
            resume_npc += 4;
        }

        frame[frame_pc_s]  = resume_pc;
        frame[frame_npc_s] = resume_npc;
        // The child's fork() returns 0; the other argument registers are the
        // parent's.
        frame[frame_so0] = 0;

        // The live FPU file is the parent's (fork runs in its trap and the
        // kernel is soft-float): snapshot it into the child context so the
        // first switch-in restores it instead of a zeroed image.
        astia_sparc_fpu_capture(value);

        return true;
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->tp = static_cast<u32>(fs_base);

        __asm__ volatile("mov %0, %%g7" : : "r"(static_cast<u32>(fs_base)) : "memory");
    }

    void context_activate_fs_base(const context* value, syscall_return& image) {
        if (value == nullptr)
            return;

        // %g7 does not survive the trap return: trap.S reloads it from the
        // saved frame.  Hand the new thread pointer to the return image
        // instead; the sun4m dispatcher copies it into the frame's %g7 slot
        // when execve moved the resume point (where %y has no meaning).
        image.raw_.tp = value->tp;
    }

    void context_abandon(context* value) {
        if (!context_is_owned(value))
            return;

        // The thread will never resume its trap.  context.S honours this flag
        // at switch-out: it records depth 0 for this context without clearing
        // the live trap_nest_depth, which still describes the running trap
        // until the incoming context is loaded.
        value->trap_abandon = 1;
    }

    void context_destroy(context* value) {
        if (!context_is_owned(value))
            return;

        // Stack-lifetime invariant: a suspended trap frame points into the
        // context's trap stack, so a context that may still resume a trap
        // must not be destroyed (and its stack must not be freed).
        if (value->trap_depth != 0)
            core::kpanic("sparc: context_destroy with trap_depth=%u",
                         static_cast<unsigned>(value->trap_depth));

        for (u32 index = 0; index < context_pool_size; ++index) {
            if (&context_pool[index] == value) {
                context_pool_used[index] = false;

                clear_context(&context_pool[index]);

                return;
            }
        }

        // Leave the registry before the storage goes away: ownership is
        // membership, so the address must stop being a context exactly when
        // it stops being live.
        unregister_heap_context(value);

        // Only the recorded allocation may be released: a context that ran on
        // the boot thread's static stack has trap_stack_owned clear, and its
        // base points into .bss.
        if (value->trap_stack_owned)
            mm::heap::free(
                reinterpret_cast<void*>(static_cast<usz>(value->trap_stack_base)));

        delete value;
    }

    void cpu::halt() {
        if (read_pil() != 0)
            write_pil(0);

        per_cpu& self = local();

        while (self.reschedule_pending.load(memory_order::acquire) == 0 &&
               !self.should_yield) {
            __asm__ volatile("nop");
        }
    }

    void cpu::interrupts() {
        per_cpu& self = local();

        // A trap dispatch runs with external interrupts masked at PIL 15
        // (trap.S raises the level before calling into C).  That mask is not
        // part of the lock bookkeeping below: a guard acquired inside the
        // trap can record PIL 0 - after a context switch resumed the trap with
        // the incoming PSR - and its release would then unmask the pending
        // device interrupt on top of the active dispatch.  Keep the trap's
        // mask instead; RETT restores the interrupted PSR when the dispatch
        // returns.
        const bool in_trap = trap_nest_depth != 0;

        if (self.mask_depth > 0) {
            self.mask_depth = self.mask_depth - 1;

            if (self.mask_depth == 0)
                write_pil(in_trap ? 0xf : self.saved_pil);

            return;
        }

        if (in_trap) {
            write_pil(0xf);

            return;
        }

        sparc_cpu::enable_interrupts();
    }

    void cpu::nointerrupts() {
        per_cpu& self = local();

        if (self.mask_depth == 0)
            self.saved_pil = read_pil();

        self.mask_depth = self.mask_depth + 1;

        write_pil(0xf);
    }

    void cpu::relax() noexcept {
        __asm__ volatile("nop");
    }

    void cpu::flush_write_combining() noexcept {
        __asm__ volatile("stbar" ::: "memory");
    }

    void cpu::store_fence() noexcept {
        __asm__ volatile("stbar" ::: "memory");
    }

    void cpu::full_fence() noexcept {
        __asm__ volatile("stbar" ::: "memory");
    }

    bool cpu::check_interrupts() {
        const u32 psr = sparc_cpu::read_psr();

        return (psr & sparc_cpu::psr_et) != 0 &&
               (psr & sparc_cpu::psr_pil_mask) != sparc_cpu::psr_pil_mask;
    }

    void cpu::set_kernel_stack(u64 stack_top) {
        local().kernel_stack_top = stack_top;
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
        online_targets.mark_online(cpu_index);
    }

    void cpu::note_offline(u32 cpu_index) {
        online_targets.mark_offline(cpu_index);
    }

    void cpu::request_local_reschedule() {
        local().reschedule_pending.store(1, memory_order::release);
    }

    bool cpu::consume_reschedule() {
        return local().reschedule_pending.exchange(0, memory_order::acq_rel) != 0;
    }

    u32 cpu::current_index() {
        return 0;
    }

    bool init_interrupts() {
        namespace sparc_timer = astia::arch::sparc::timer;

        if (!sparc_timer::available() &&
            !sparc_timer::install_source(sparc_timer::slavio_source()))
            return false;

        // The generic IRQ router is still the stage dispatcher; what the
        // generic timer contract needs from this hook is the running Slavio
        // tick and its source descriptor.
        return sparc_timer::start_periodic(
            astia::plat::sparc_sun4m::timer::interrupt_interval_ms);
    }

    u64 breakpoint_hits() {
        return 0;
    }

    u64 timer_ticks() {
        return astia::arch::sparc::timer::ticks();
    }

    u32 timer_hz() {
        return astia::arch::sparc::timer::tick_hz();
    }

    u64 timer_ns() {
        return astia::arch::sparc::timer::now_ns();
    }

    u32 timer_resolution_ns() {
        return astia::arch::sparc::timer::resolution_ns();
    }

    void arm_next_event(u64 deadline_ns) {
        // Shortens the comparator for an earlier deadline (or drops the
        // deadline for 0); the periodic tick keeps its absolute deadline and
        // is always reinstated by the interrupt handler.
        astia::arch::sparc::timer::arm_next_event_ns(deadline_ns);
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

    namespace sparc {
        void notify_timer_tick(bool from_user) {
            if (tick_hook != nullptr)
                tick_hook(from_user);
        }

        u32 timer_counter() {
            return astia::plat::sparc_sun4m::timer::read_counter(
                astia::plat::sparc_sun4m::system_timer_base);
        }

        void start_periodic_timer(u32 interval_ms) {
            (void) timer::start_periodic(interval_ms);
        }

        void stop_periodic_timer() {
            timer::stop_periodic();
        }
    } // namespace sparc
} // namespace astia::arch

// Weakly referenced from the stage IRQ dispatcher: the generic image owns the
// Slavio timer through the shared source.  The dispatcher already
// acknowledged the limit; this accounts the period, runs whatever expired,
// and reinstates the earliest deadline (the periodic tick never stops here).
extern "C" void astia_sparc_timer_interrupt() {
    namespace sparc_timer = astia::arch::sparc::timer;

    const sparc_timer::event what = sparc_timer::interrupt();

    if (what == sparc_timer::event::tick) {
        // A scheduler hook normally services the tick (it runs the timer
        // queues and the AIO poll).  Before the scheduler registers, or in a
        // bare bring-up, a deadline coinciding with the tick must still be
        // serviced here.
        if (astia::arch::tick_hook != nullptr) {
            astia::arch::sparc::notify_timer_tick(false);
        }
        else {
            astia::core::run_timers(sparc_timer::now_ns());
            astia::sys::io_poll_tick();
        }
    }
    else if (what == sparc_timer::event::deadline) {
        // A parked deadline fired between two ticks: service it without
        // charging a scheduler tick.  io_poll_tick folds the AIO deadlines
        // back in through arm_next_event.
        astia::core::run_timers(sparc_timer::now_ns());
        astia::sys::io_poll_tick();
    }

    sparc_timer::rearm();
}

namespace astia::dev {
    // sun4m has no 16550: the legacy byte-PIO bus and IRQ line are absent, so
    // the UART init steps skip themselves.
    constinit pio_bus  uart16550_platform_pio{};
    constinit irq_line uart16550_platform_irq{};
} // namespace astia::dev
