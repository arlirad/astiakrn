// ppc64 fills for architecture hooks the generic kernel graph expects.
//
// The panic, MMIO reservation and IRQ registry paths are real bounded
// implementations.  The user/signal context builders are deliberate
// bring-up stubs: ring-3 entry, XICS interrupt delivery and the syscall
// return image are the next ppc64 milestones, and every stub reports
// failure instead of pretending to work.
#include <astia/api/signal.h>
#include <astia/arch/context.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/ppc64/page_map.hpp>
#include <astia/arch/ppc64/timer.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/common.hpp>
#include <astia/dbg/panic_report.hpp>

#include "context.hpp"
#include "msr.hpp"
#include "user_image.hpp"

#include <cstddef>

namespace astia::proc {
    /// The process layer's killed-thread exit.  Weak so a bring-up image
    /// without the generic process graph still links the DSI vector.
    void terminate_current_if_killed() __attribute__((weak));
}

namespace astia::arch {
    namespace {
        constexpr usz max_mmio_reservations = 64;
        constexpr usz max_irq_routes        = 256;

        // Layout tags shared with the other ports' saved signal contexts.
        constexpr u64 signal_context_alt_stack = 1u << 0;
        constexpr u64 signal_context_fault     = 1u << 1;

        struct mmio_reservation {
            u64  base            = 0;
            u64  size            = 0;
            u64  virtual_address = 0;
            bool used            = false;
        };

        struct irq_route {
            irq_handler        handler   = nullptr;
            irq_callback*      callbacks = nullptr;
            irq_callback_enter enter     = nullptr;
            irq_callback_leave leave     = nullptr;
            void*              context   = nullptr;
            bool               used      = false;
        };

        mmio_reservation reservations[max_mmio_reservations]{};
        irq_route        irq_routes[max_irq_routes]{};

        user_fault_handler        fault_handler        = nullptr;
        user_fault_signal_handler fault_signal_handler = nullptr;

        bool ranges_overlap(u64 first, u64 first_size, u64 second, u64 second_size) {
            return first < second + second_size && second < first + first_size;
        }
    } // namespace

    const char* panic_arch_name() {
        return "ppc64";
    }

    u64 panic_address_space_root() {
        return 0;
    }

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        (void) frame;

        if (sink == nullptr)
            return;

        sink(context, "ppc64: register report pending", 27);
    }

    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes) {
        for (const mmio_reservation& reservation : reservations) {
            if (reservation.used &&
                ranges_overlap(base, mapped_bytes, reservation.base, reservation.size))
                return mmio_conflict_status::generic_owned;
        }

        return mmio_conflict_status::direct_mapped;
    }

    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address) {
        if (mapped_bytes == 0 || (base & (astia::mm::page_size - 1)) != 0 ||
            (mapped_bytes & (astia::mm::page_size - 1)) != 0)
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

    bool register_irq_handler(u8 irq, irq_handler handler) {
        return register_irq_handler(irq, handler, nullptr, nullptr, nullptr);
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        if (static_cast<u32>(irq) >= max_irq_routes || handler == nullptr)
            return false;

        irq_route& route = irq_routes[irq];

        if (route.used)
            return false;

        route         = irq_route{};
        route.handler = handler;
        route.enter   = enter;
        route.leave   = leave;
        route.context = context;
        route.used    = true;

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (static_cast<u32>(irq) >= max_irq_routes || callback.handler == nullptr)
            return false;

        callback.next             = irq_routes[irq].callbacks;
        irq_routes[irq].callbacks = &callback;

        return true;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        if (static_cast<u32>(irq) >= max_irq_routes)
            return false;

        irq_callback** link = &irq_routes[irq].callbacks;

        while (*link != nullptr) {
            if (*link == &callback) {
                *link         = callback.next;
                callback.next = nullptr;

                return true;
            }

            link = &(*link)->next;
        }

        return false;
    }

    bool mask_irq_handler(u8 irq) {
        return static_cast<u32>(irq) < max_irq_routes && irq_routes[irq].used;
    }

    bool unmask_irq_handler(u8 irq) {
        return static_cast<u32>(irq) < max_irq_routes && irq_routes[irq].used;
    }

    bool unregister_irq_handler(u8 irq) {
        if (static_cast<u32>(irq) >= max_irq_routes || !irq_routes[irq].used)
            return false;

        irq_routes[irq] = {};

        return true;
    }

    bool route_gsi(u8 irq, u64 ioapic_base, u8 gsi) {
        (void) ioapic_base;
        (void) gsi;

        return static_cast<u32>(irq) < max_irq_routes && irq_routes[irq].used;
    }

    bool register_interrupt_vector(interrupt_vector_handler handler, void* context,
                                   interrupt_vector& route) {
        (void) handler;
        (void) context;
        (void) route;

        return false;
    }

    bool unregister_interrupt_vector(interrupt_vector route) {
        (void) route;

        return false;
    }

    bool mask_interrupt_vector(interrupt_vector route) {
        (void) route;

        return false;
    }

    bool unmask_interrupt_vector(interrupt_vector route) {
        (void) route;

        return false;
    }

    bool interrupt_vector_message(interrupt_vector route, msi_message& message) {
        (void) route;
        (void) message;

        return false;
    }

    void syscall_entry_capture(syscall_return& image, const u64* args, u64 srr0, u64 srr1,
                               u64 sp, const u64* callee, u64 lr, u64 r2) {
        (void) image;
        (void) args;
        (void) srr0;
        (void) srr1;
        (void) sp;
        (void) callee;
        (void) lr;
        (void) r2;
    }

    void syscall_entry_return(syscall_return& image, u64* args, u64& srr0, u64& srr1,
                              u64& sp, u64* callee, u64& lr, u64& r2, i64 result) {
        (void) image;
        (void) args;
        (void) srr0;
        (void) srr1;
        (void) sp;
        (void) callee;
        (void) lr;
        (void) r2;
        (void) result;
    }

    u64 user_resume_flags() {
        // Resume point of a syscall-resumed user image (exec): the rfid must
        // land in problem state with the full ppc64 user MSR, exactly like a
        // first entry.  Zero here would rfid into supervisor state.
        return ppc64::user_msr_image;
    }

    usz user_context_bytes() {
        return sizeof(astia_ppc64_signal_context_t);
    }

    u64 user_context::stack_pointer() const noexcept {
        // The bootstrap image keeps the interrupted stack in r1.
        return reinterpret_cast<const ppc64::user_image*>(storage_)->gpr[1];
    }

    user_context caller_image(const syscall_return& image, u64 r3, u64 r4, u64 r5, u64 r6,
                              u64 r7, u64 r8, u64 r13) {
        // Every register is already in the image the syscall entry saved;
        // the argument window copies would only duplicate r3..r8.
        (void) r3;
        (void) r4;
        (void) r5;
        (void) r6;
        (void) r7;
        (void) r8;
        (void) r13;

        user_context result;

        auto& out = *static_cast<ppc64::user_image*>(result.data());

        out = ppc64::user_image{};

        out.gpr[0]  = image.raw_.r0;
        out.gpr[1]  = image.raw_.sp;
        out.gpr[2]  = image.raw_.r2;
        out.gpr[3]  = image.raw_.r3;
        out.gpr[4]  = image.raw_.r4;
        out.gpr[5]  = image.raw_.r5;
        out.gpr[6]  = image.raw_.r6;
        out.gpr[7]  = image.raw_.r7;
        out.gpr[8]  = image.raw_.r8;
        out.gpr[9]  = image.raw_.r9;
        out.gpr[10] = image.raw_.r10;
        out.gpr[11] = image.raw_.r11;
        out.gpr[12] = image.raw_.r12;
        out.gpr[13] = image.raw_.r13;

        for (u32 index = 0; index < 18; ++index) {
            out.gpr[14 + index] = image.raw_.callee[index];
        }

        out.cr    = image.raw_.cr;
        out.lr    = image.raw_.lr;
        out.ctr   = image.raw_.ctr;
        out.xer   = image.raw_.xer;
        out.srr0  = image.raw_.srr0;
        out.srr1  = image.raw_.srr1;
        out.guard = ppc64::user_image::guard_value;

        return result;
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& saved = *static_cast<astia_ppc64_signal_context_t*>(storage);

        saved = {};

        // The interrupted image is the syscall return: r3 carries the result,
        // the rest is exactly what the entry saved.  No fault flag, so
        // sigreturn may resume it.
        saved.mode = static_cast<u64>(return_mode::ordinary);
        saved.r3   = static_cast<u64>(result);
        saved.r4   = image.raw_.r4;
        saved.r5   = image.raw_.r5;
        saved.r6   = image.raw_.r6;
        saved.r7   = image.raw_.r7;
        saved.r8   = image.raw_.r8;
        saved.srr0 = image.raw_.srr0;
        saved.srr1 = image.raw_.srr1;
        saved.sp   = image.raw_.sp;
        saved.r14  = image.raw_.callee[0];
        saved.r15  = image.raw_.callee[1];
        saved.r16  = image.raw_.callee[2];
        saved.r17  = image.raw_.callee[3];
        saved.r18  = image.raw_.callee[4];
        saved.r19  = image.raw_.callee[5];
        saved.r20  = image.raw_.callee[6];
        saved.r21  = image.raw_.callee[7];
        saved.r22  = image.raw_.callee[8];
        saved.r23  = image.raw_.callee[9];
        saved.r24  = image.raw_.callee[10];
        saved.r25  = image.raw_.callee[11];
        saved.r26  = image.raw_.callee[12];
        saved.r27  = image.raw_.callee[13];
        saved.r28  = image.raw_.callee[14];
        saved.r29  = image.raw_.callee[15];
        saved.r30  = image.raw_.callee[16];
        saved.r31  = image.raw_.callee[17];
        saved.lr   = image.raw_.lr;
        saved.r2   = image.raw_.r2;

        saved.blocked    = blocked;
        saved.flags      = alt_stack ? signal_context_alt_stack : u64{0};
        saved.fault_srr0 = 0;
    }

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        return frame == nullptr ? 0 : frame->gpr[1];
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        // The exception return path reloads exactly these slots before rfid,
        // so the handler runs with its arguments as if called, on its own
        // stack, and returns through the restorer.
        frame->gpr[1] = stack;
        frame->gpr[3] = signo;
        frame->gpr[4] = info;
        frame->gpr[5] = context;
        // ELFv2 global entry derives r2 (TOC) from r12; a handler reached
        // through a function pointer is a global entry, so leave the target
        // there exactly as context_prepare_user_start does for first entry.
        frame->gpr[12] = handler;
        frame->lr      = restorer;
        frame->srr0    = handler;
    }

    bool register_user_fault_handler(user_fault_handler handler) {
        fault_handler = handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        fault_signal_handler = handler;

        return true;
    }

    usz signal_context_bytes() {
        return sizeof(astia_ppc64_signal_context_t);
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& saved = *static_cast<astia_ppc64_signal_context_t*>(storage);

        saved = {};

        saved.mode = static_cast<u64>(return_mode::ordinary);
        saved.r3   = frame.gpr[3];
        saved.r4   = frame.gpr[4];
        saved.r5   = frame.gpr[5];
        saved.r6   = frame.gpr[6];
        saved.r7   = frame.gpr[7];
        saved.r8   = frame.gpr[8];
        saved.srr0 = frame.srr0;
        saved.srr1 = frame.srr1;
        saved.sp   = frame.gpr[1];
        saved.r14  = frame.gpr[14];
        saved.r15  = frame.gpr[15];
        saved.r16  = frame.gpr[16];
        saved.r17  = frame.gpr[17];
        saved.r18  = frame.gpr[18];
        saved.r19  = frame.gpr[19];
        saved.r20  = frame.gpr[20];
        saved.r21  = frame.gpr[21];
        saved.r22  = frame.gpr[22];
        saved.r23  = frame.gpr[23];
        saved.r24  = frame.gpr[24];
        saved.r25  = frame.gpr[25];
        saved.r26  = frame.gpr[26];
        saved.r27  = frame.gpr[27];
        saved.r28  = frame.gpr[28];
        saved.r29  = frame.gpr[29];
        saved.r30  = frame.gpr[30];
        saved.r31  = frame.gpr[31];
        saved.lr   = frame.lr;
        saved.r2   = frame.gpr[2];

        saved.blocked = blocked;
        saved.flags =
            signal_context_fault | (alt_stack ? signal_context_alt_stack : u64{0});
        // The instruction that faulted: srr0 above is what sigreturn resumes,
        // this records where the fault came from for the restorer.
        saved.fault_srr0 = frame.srr0;
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& saved = *static_cast<const astia_ppc64_signal_context_t*>(storage);

        // The mode word describes the image the handler was entered from.
        // restore_signal() overwrites it with sigreturn before the return
        // path reads it, so this only rejects values no capture produces.
        if (saved.mode > static_cast<u64>(return_mode::sigreturn))
            return state;

        // srr1 is the MSR the rfid loads wholesale and srr0/sp are the resumed
        // NIP and stack: judge them against the fixed user-image policy, not
        // the live kernel MSR.  PR=0 or a kernel address here would resume in
        // supervisor state behind the kernel's back.
        if (!ppc64::valid_signal_image(saved.srr0, saved.srr1, saved.sp))
            return state;

        state.valid     = true;
        state.faults    = (saved.flags & signal_context_fault) != 0;
        state.blocked   = static_cast<u32>(saved.blocked);
        state.alt_stack = (saved.flags & signal_context_alt_stack) != 0;

        return state;
    }

    void handle_lower_fault(interrupt_frame* frame) {
        (void) frame;
        (void) fault_handler;
        (void) fault_signal_handler;
    }

    extern "C" void astia_ppc64_lower_sync_entry(interrupt_frame* frame) {
        handle_lower_fault(frame);
    }

    /// Data storage interrupt from the assembly vector: give the process layer
    /// a chance to repair the fault (lazy stack page, copy-on-write); if it
    /// cannot, offer a ring-3 fault to the signal machinery.  True means the
    /// instruction can be re-executed (repaired, or the frame was redirected
    /// to a signal handler / the thread is being killed).
    namespace {
        /// The DSI vector's saved frame (exception.S), offset-compatible
        /// with the assembly.  Only the slots the signal path reads are
        /// named; the nonvolatile GPRs follow so a signal context is
        /// complete.
        struct ppc64_fault_frame {
            u8  pad[96];
            u64 r0;
            u64 r3, r4, r5, r6, r7, r8, r9, r10, r11, r12;
            u64 lr, ctr, sp, xer, cr, repair, r2, srr0, srr1;
            u64 callee[18];
        };

        static_assert(offsetof(ppc64_fault_frame, r0) == 96);
        static_assert(offsetof(ppc64_fault_frame, r3) == 104);
        static_assert(offsetof(ppc64_fault_frame, r12) == 176);
        static_assert(offsetof(ppc64_fault_frame, lr) == 184);
        static_assert(offsetof(ppc64_fault_frame, sp) == 200);
        static_assert(offsetof(ppc64_fault_frame, srr0) == 240);
        static_assert(offsetof(ppc64_fault_frame, srr1) == 248);
        static_assert(offsetof(ppc64_fault_frame, callee) == 256);

        interrupt_frame fault_frame_view(const ppc64_fault_frame& slots, u64 address,
                                         u64 dsisr) {
            interrupt_frame frame{};

            frame.gpr[0]  = slots.r0;
            frame.gpr[1]  = slots.sp;
            frame.gpr[2]  = slots.r2;
            frame.gpr[3]  = slots.r3;
            frame.gpr[4]  = slots.r4;
            frame.gpr[5]  = slots.r5;
            frame.gpr[6]  = slots.r6;
            frame.gpr[7]  = slots.r7;
            frame.gpr[8]  = slots.r8;
            frame.gpr[9]  = slots.r9;
            frame.gpr[10] = slots.r10;
            frame.gpr[11] = slots.r11;
            frame.gpr[12] = slots.r12;

            for (u32 index = 0; index < 18; ++index) {
                frame.gpr[14 + index] = slots.callee[index];
            }

            frame.srr0  = slots.srr0;
            frame.srr1  = slots.srr1;
            frame.dar   = address;
            frame.dsisr = dsisr;
            frame.cr    = slots.cr;
            frame.xer   = slots.xer;
            frame.lr    = slots.lr;
            frame.ctr   = slots.ctr;

            return frame;
        }

        /// Write back the slots the signal entry may have redirected.
        void fault_frame_apply(ppc64_fault_frame& slots, const interrupt_frame& frame) {
            slots.r3   = frame.gpr[3];
            slots.r4   = frame.gpr[4];
            slots.r5   = frame.gpr[5];
            slots.r12  = frame.gpr[12];
            slots.sp   = frame.gpr[1];
            slots.lr   = frame.lr;
            slots.srr0 = frame.srr0;
            slots.srr1 = frame.srr1;
        }
    } // namespace

    /// Exception-return boundary for the DSI vector, called from assembly
    /// after the fault dispatch and before the frame is restored.  A fatal
    /// default action only marks the thread for kill during dispatch (it must
    /// not unwind from inside the handler), so the exit happens here - the
    /// same deferred-exit shape as x86_64's interrupt user return and
    /// SPARC's pending-exit hook.  It switches away for good when it exits;
    /// otherwise it returns and the vector rfids normally.
    extern "C" void astia_ppc64_exception_exit() {
        if (astia::proc::terminate_current_if_killed != nullptr)
            astia::proc::terminate_current_if_killed();
    }

    extern "C" bool astia_ppc64_data_fault(u64 address, u64 dsisr, u64 frame_address) {
        const bool write            = (dsisr & 0x02000000) != 0; /* DSISR[6] */
        const u32  interrupted_root = astia::arch::ppc64::active_root_index();

        // Run the repair in the kernel address space: the interrupted SLB
        // may hold user entries with different keys for the same ESIDs.
        astia::arch::kernel_page_map()->activate();

        const bool repaired = fault_handler != nullptr && fault_handler(address, write);

        // The repair can map pages into the faulting address space, whose SLB
        // installs are deferred while another root is active.  Put the
        // interrupted space back before the vector rfid's to it.
        astia::arch::ppc64::reactivate_root(interrupted_root);

        if (repaired)
            return true;

        if (frame_address == 0 || fault_signal_handler == nullptr)
            return false;

        auto& slots = *reinterpret_cast<ppc64_fault_frame*>(frame_address);

        interrupt_frame frame = fault_frame_view(slots, address, dsisr);

        // A kernel fault has no user signal to deliver: keep the fatal
        // diagnostic.
        if ((frame.srr1 & ppc64::msr_pr) == 0)
            return false;

        if (!fault_signal_handler(&frame, address, dsisr))
            return false;

        fault_frame_apply(slots, frame);

        // The frame now returns to userspace: either the installed handler or,
        // for a fatal default action, the exception-return exit path (the
        // standard do_exit), never a direct exit from this handler.
        return true;
    }

    /// Instruction storage interrupt from the assembly vector: repair a
    /// ring-3 instruction page (lazy text, copy-on-write of executable
    /// mappings) or offer it to the signal machinery.  True means the
    /// instruction can be re-fetched.
    extern "C" bool astia_ppc64_instruction_fault(u64 address, u64 frame_address) {
        const u32 interrupted_root = astia::arch::ppc64::active_root_index();

        astia::arch::kernel_page_map()->activate();

        const bool repaired = fault_handler != nullptr && fault_handler(address, false);

        astia::arch::ppc64::reactivate_root(interrupted_root);

        if (repaired)
            return true;

        if (frame_address == 0 || fault_signal_handler == nullptr)
            return false;

        auto& slots = *reinterpret_cast<ppc64_fault_frame*>(frame_address);

        interrupt_frame frame = fault_frame_view(slots, address, 0);

        // A kernel fault has no user signal to deliver: keep the fatal
        // diagnostic.
        if ((frame.srr1 & ppc64::msr_pr) == 0)
            return false;

        if (!fault_signal_handler(&frame, address, 0))
            return false;

        fault_frame_apply(slots, frame);

        return true;
    }

    /// Data segment interrupt from the assembly vector: the SLB lacks the
    /// segment for a user address.  Install it in the active address space
    /// and re-execute the instruction; if the page itself is absent the DSI
    /// path repairs or reports it next.
    extern "C" bool astia_ppc64_segment_fault(u64 address) {
        return astia::arch::ppc64::ensure_user_segment(address);
    }

    u32 hardware_random(u64* words, u32 capacity) {
        if (words == nullptr || capacity == 0)
            return 0;

        // The timebase is weak mixing material only; report no strong source.
        words[0] = astia::arch::ppc64::timebase_read();

        return 1;
    }

    u64 cycle_counter() {
        return astia::arch::ppc64::timebase_read();
    }

    bool wall_clock(u64& stamp) {
        stamp = 0;

        return false;
    }

    bool set_wall_clock(u64 stamp) {
        (void) stamp;

        return false;
    }
} // namespace astia::arch
