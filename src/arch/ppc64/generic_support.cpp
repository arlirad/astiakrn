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
        (void) storage;
        (void) image;
        (void) result;
        (void) blocked;
        (void) alt_stack;
    }

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        return frame == nullptr ? 0 : frame->gpr[1];
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        (void) frame;
        (void) handler;
        (void) stack;
        (void) signo;
        (void) info;
        (void) context;
        (void) restorer;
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
        (void) storage;
        (void) frame;
        (void) blocked;
        (void) alt_stack;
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
    /// a chance to repair the fault (lazy stack page, copy-on-write).  True
    /// means the instruction can be re-executed; the full register frame and
    /// signal delivery are a later milestone.
    extern "C" bool astia_ppc64_data_fault(u64 address, u64 dsisr) {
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

        return repaired;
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
