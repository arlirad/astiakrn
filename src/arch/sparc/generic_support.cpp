#include <astia/api/signal.h>
#include <astia/arch/context.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/sparc/user_fault.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/dbg/panic_report.hpp>

#include "context.hpp"
#include "cpu.hpp"
#include "mmu.hpp"
#include "power.hpp"

// Architecture hooks the generic kernel graph expects from a SPARC port.
// The MMIO reservation bookkeeping and the IRQ callback tables are complete
// for a single CPU; the user-mode context builders and the vector/MSI surface
// are honest bring-up failures (no PCI, no MSI, user entry is M4).
namespace astia::arch {
    const char* panic_arch_name() {
        return "sparc";
    }

    u64 panic_address_space_root() {
        return sparc::mmu::read_context();
    }

    namespace {
        char* append_text(char* cursor, const char* text) {
            while (*text != '\0') {
                *cursor++ = *text++;
            }

            return cursor;
        }

        char* append_hex(char* cursor, u64 value) {
            cursor = append_text(cursor, "0x");

            bool started = false;

            for (u32 shift = 60; shift < 64; shift -= 4) {
                const u32 nibble = static_cast<u32>((value >> shift) & 0xfu);

                if (nibble == 0 && !started && shift != 0)
                    continue;

                started = true;
                *cursor++ =
                    static_cast<char>(nibble < 10 ? '0' + nibble : 'a' + nibble - 10);
            }

            return cursor;
        }
    } // namespace

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        if (sink == nullptr)
            return;

        char line[96];

        char* cursor = line;

        if (frame != nullptr) {
            const auto* value = static_cast<const interrupt_frame*>(frame);

            cursor = append_text(cursor, "pc=");
            cursor = append_hex(cursor, value->pc);
            cursor = append_text(cursor, " npc=");
            cursor = append_hex(cursor, value->npc);
            cursor = append_text(cursor, " psr=");
            cursor = append_hex(cursor, value->psr);
            cursor = append_text(cursor, " sp=");
            cursor = append_hex(cursor, value->sp);
            cursor = append_text(cursor, " tbr=");
            cursor = append_hex(cursor, value->tbr);
        }
        else {
            // Without a trap frame there is no readable PC on SPARC V8
            // (only %npc is accessible through rett/call); report the
            // processor state that is readable.
            cursor = append_text(cursor, "psr=");
            cursor = append_hex(cursor, sparc::cpu::read_psr());
            cursor = append_text(cursor, " tbr=");
            cursor = append_hex(cursor, sparc::cpu::read_tbr());
        }

        sink(context, line, static_cast<u32>(cursor - line));
    }

    namespace platform {
        void debug_exit(u32 status) {
            (void) status;

            astia::plat::sparc_sun4m::power::power_down();
        }
    } // namespace platform

    namespace {
        constexpr usz max_mmio_reservations = 64;

        struct mmio_reservation {
            u64  base            = 0;
            u64  size            = 0;
            u64  virtual_address = 0;
            bool used            = false;
        };

        mmio_reservation reservations[max_mmio_reservations]{};

        [[nodiscard]] bool ranges_overlap(u64 first, u64 first_size, u64 second,
                                          u64 second_size) {
            return first < second + second_size && second < first + first_size;
        }

        constexpr usz max_irq_routes = 32;

        struct irq_route {
            irq_handler        handler   = nullptr;
            irq_callback*      callbacks = nullptr;
            irq_callback_enter enter     = nullptr;
            irq_callback_leave leave     = nullptr;
            void*              context   = nullptr;
            bool               used      = false;
        };

        irq_route irq_routes[max_irq_routes]{};

        [[maybe_unused]] user_fault_handler        user_fault_hook        = nullptr;
        [[maybe_unused]] user_fault_signal_handler user_fault_signal_hook = nullptr;
    } // namespace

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
        if (mapped_bytes == 0 || (base & 0xfffu) != 0 || (mapped_bytes & 0xfffu) != 0)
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
        if (irq >= max_irq_routes || handler == nullptr || irq_routes[irq].used)
            return false;

        irq_routes[irq] = {handler, nullptr, enter, leave, context, true};

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (irq >= max_irq_routes || callback.handler == nullptr ||
            callback.next != nullptr)
            return false;

        irq_callback*& head = irq_routes[irq].callbacks;
        if (head == nullptr) {
            head = &callback;

            return true;
        }

        for (irq_callback* node = head; node != nullptr; node = node->next) {
            if (node == &callback)
                return false;

            if (node->next == nullptr) {
                node->next = &callback;

                return true;
            }
        }

        return false;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        if (irq >= max_irq_routes)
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
        return irq < max_irq_routes && irq_routes[irq].used;
    }

    bool unmask_irq_handler(u8 irq) {
        return irq < max_irq_routes && irq_routes[irq].used;
    }

    bool unregister_irq_handler(u8 irq) {
        if (irq >= max_irq_routes || !irq_routes[irq].used)
            return false;

        irq_routes[irq] = {};

        return true;
    }

    bool route_gsi(u8, u64, u8) {
        // sun4m has no IOAPIC: Slavio routes its own sources to CPU levels.
        return false;
    }

    bool register_interrupt_vector(interrupt_vector_handler, void*,
                                   interrupt_vector& route) {
        route = {};

        return false;
    }

    bool unregister_interrupt_vector(interrupt_vector) {
        return false;
    }

    bool mask_interrupt_vector(interrupt_vector) {
        return false;
    }

    bool unmask_interrupt_vector(interrupt_vector) {
        return false;
    }

    bool interrupt_vector_message(interrupt_vector, msi_message&) {
        // No MSI on sun4m.
        return false;
    }

    void load_interrupts() {
        // The trap table is installed by start.S; there is no separate table
        // to load here.
    }

    static_assert(sizeof(user_image) <= max_user_context_bytes);

    namespace {
        extern "C" i64 astia_syscall_dispatch(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3,
                                              u64 a4, u64 a5, syscall_return* image)
            __attribute__((weak));

        /// Capture the live floating-point file into the signal-context
        /// extension (context.S).
        extern "C" void astia_sparc_capture_signal_fp(fpu_state* storage);

        /// Saved signal context handed to a handler and back through
        /// sigreturn.  `image` is the syscall_return prefix the entry
        /// restores; the trailing fields describe what restoring it implies.
        /// `fp` is the versioned FP extension after the frozen 256-byte base.
        struct signal_context {
            user_image image;
            u64        blocked;
            u64        flags; // bit 0: alt stack, bit 1: fault
            u64        fault_pc;
            fpu_state  fp;
        };

        static_assert(sizeof(signal_context) <= max_signal_context_bytes);
        static_assert(sizeof(signal_context) == sizeof(astia_sparc_signal_context_v2_t));

        // The generic signal code treats the context as opaque words, but
        // sigreturn writes it back field by field through
        // astia_sparc_signal_context_t.  Pin every mirrored field so a
        // reordering on either side fails the build instead of silently
        // restoring the wrong register.
        static_assert(__builtin_offsetof(signal_context, image) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, mode));
        static_assert(__builtin_offsetof(user_image, mode) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, mode));
        static_assert(__builtin_offsetof(user_image, o) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, o0));
        static_assert(__builtin_offsetof(user_image, pc) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, pc));
        static_assert(__builtin_offsetof(user_image, npc) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, npc));
        static_assert(__builtin_offsetof(user_image, psr) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, psr));
        static_assert(__builtin_offsetof(user_image, sp) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, sp));
        static_assert(__builtin_offsetof(user_image, o7) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, o7));
        static_assert(__builtin_offsetof(user_image, l) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, l0));
        static_assert(__builtin_offsetof(user_image, i) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, i0));
        static_assert(__builtin_offsetof(user_image, tp) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, tp));
        static_assert(__builtin_offsetof(signal_context, blocked) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, blocked));
        static_assert(__builtin_offsetof(signal_context, flags) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, flags));
        static_assert(__builtin_offsetof(signal_context, fault_pc) ==
                      __builtin_offsetof(astia_sparc_signal_context_t, fault_pc));

        // The FP tail is the versioned extension: fpu_state.valid is the
        // header's version word, and regs[] must start 8-byte aligned
        // because the assembly moves it as doubleword pairs.
        static_assert(__builtin_offsetof(signal_context, fp) ==
                      __builtin_offsetof(astia_sparc_signal_context_v2_t, fp));
        static_assert(__builtin_offsetof(fpu_state, regs) ==
                      __builtin_offsetof(astia_sparc_signal_fp_t, regs));
        static_assert(__builtin_offsetof(fpu_state, fsr) ==
                      __builtin_offsetof(astia_sparc_signal_fp_t, fsr));
        static_assert(__builtin_offsetof(fpu_state, fprs) ==
                      __builtin_offsetof(astia_sparc_signal_fp_t, fprs));
        static_assert(__builtin_offsetof(fpu_state, valid) ==
                      __builtin_offsetof(astia_sparc_signal_fp_t, version));

        constexpr u64 signal_context_alt_stack = 1u << 0;
        constexpr u64 signal_context_fault     = 1u << 1;
    } // namespace

    void syscall_entry_capture(syscall_return& image, const u64* args, u64 pc, u64 npc,
                               u64 psr, u64 sp, const u64* callee, u64 fp, u64 lr, u64 o7,
                               u64 y) {
        auto& out = image.raw_;

        out.mode = static_cast<u64>(return_mode::ordinary);

        for (u32 index = 0; index < 6; ++index) {
            out.o[index] = args[index];
        }

        out.pc  = pc;
        out.npc = npc;
        out.psr = psr;
        out.sp  = sp;
        out.o7  = o7;
        // %y travels to the signal context through the image's unused thread
        // pointer slot: the syscall-return contract carries no %y, but a
        // handler must resume with the interrupted value.
        out.tp = y;

        for (u32 index = 0; index < 8; ++index) {
            out.l[index] = callee[index];
        }

        for (u32 index = 0; index < 6; ++index) {
            out.i[index] = callee[8 + index];
        }

        out.i[6] = fp;
        out.i[7] = lr;
    }

    void syscall_entry_return(syscall_return& image, u64* args, u64& pc, u64& npc,
                              u64& psr, u64& sp, u64* callee, u64& fp, u64& lr, u64& o7,
                              u64& y, i64 result) {
        const return_mode mode = image.mode();

        if (mode == return_mode::ordinary) {
            args[0] = static_cast<u64>(result);
        }
        else {
            // signal and sigreturn both replace the interrupted image.  A
            // signal handler starts with signo in %o0; sigreturn restores the
            // interrupted return value.
            args[0] =
                mode == return_mode::signal ? image.raw_.o[0] : static_cast<u64>(result);
        }

        for (u32 index = 1; index < 6; ++index) {
            args[index] = image.raw_.o[index];
        }

        for (u32 index = 0; index < 8; ++index) {
            callee[index] = image.raw_.l[index];
        }

        for (u32 index = 0; index < 6; ++index) {
            callee[8 + index] = image.raw_.i[index];
        }

        // The pre-RETT PSR keeps the live trap window's CWP: the window the
        // return installs is CWP+1, whatever ring position the saved image
        // was captured in.  PIL and EF are kernel-owned on a user return.
        pc  = image.raw_.pc;
        npc = image.raw_.npc;
        psr = (image.raw_.psr & ~0x1full & ~0xf00u & ~0x1000u) | (psr & 0x1full);
        sp  = image.raw_.sp;
        fp  = image.raw_.i[6];
        lr  = image.raw_.i[7];
        o7  = image.raw_.o7;
        y   = image.raw_.tp;
    }

    u64 user_resume_flags() {
        // The pre-RETT PSR is synthesized by set_resume_point(): supervisor
        // now, returning to user, traps off.  No extra user flags.
        return 0;
    }

    usz user_context_bytes() {
        return sizeof(user_image);
    }

    u64 user_context::stack_pointer() const noexcept {
        return static_cast<const user_image*>(data())->sp;
    }

    user_context caller_image(const syscall_return& image, u64 a0, u64 a1, u64 a2, u64 a3,
                              u64 a4, u64 a5, u64 fs_base) {
        user_context result;

        auto& out = *static_cast<user_image*>(result.data());

        out.mode = static_cast<u64>(return_mode::ordinary);
        out.o[0] = a0;
        out.o[1] = a1;
        out.o[2] = a2;
        out.o[3] = a3;
        out.o[4] = a4;
        out.o[5] = a5;
        out.pc   = image.raw_.pc;
        out.npc  = image.raw_.npc;
        out.psr  = image.raw_.psr;
        out.sp   = image.raw_.sp;
        out.o7   = image.raw_.o7;

        for (u32 index = 0; index < 8; ++index) {
            out.l[index] = image.raw_.l[index];
        }

        for (u32 index = 0; index < 8; ++index) {
            out.i[index] = image.raw_.i[index];
        }

        out.tp = fs_base;

        return result;
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<signal_context*>(storage);

        out            = signal_context{};
        out.image.mode = static_cast<u64>(return_mode::ordinary);
        out.image.o[0] = static_cast<u64>(result);

        for (u32 index = 1; index < 6; ++index) {
            out.image.o[index] = image.raw_.o[index];
        }

        out.image.pc  = image.raw_.pc;
        out.image.npc = image.raw_.npc;
        // EF and PIL are kernel-owned: the fp-disabled trap turns EF on and
        // leaves it in the live PSR, so the trap that delivered this signal
        // can carry EF=1 here even though the return path clears it again.
        // The stored image is validated on sigreturn (which rejects both
        // bits), so a context captured with EF set would be unrestorable.
        out.image.psr = image.raw_.psr & ~(0x1000u | 0xf00u);
        out.image.sp  = image.raw_.sp;
        out.image.o7  = image.raw_.o7;

        for (u32 index = 0; index < 8; ++index) {
            out.image.l[index] = image.raw_.l[index];
            out.image.i[index] = image.raw_.i[index];
        }

        // %y has no slot in the prefix; it rides in the unused thread-pointer
        // slot and syscall_entry_return reads it back into the return frame.
        out.image.tp = image.raw_.tp;

        // A ring-3 TA carries its final resume point only after the
        // dispatcher has run; if the handler returns without touching the
        // context, sigreturn must resume after the TA, not execute it again.
        // The TA address is kept in the high half of `mode`; an image whose
        // PC was already moved (execve) stores 0, so no substitution applies.
        const bool resume_moved = (image.raw_.mode & syscall_return::resume_moved) != 0;
        const bool ordinary     = image.mode() == return_mode::ordinary;
        const u64  interrupted  = ordinary && !resume_moved ? image.raw_.pc : 0;

        out.image.mode = static_cast<u64>(return_mode::ordinary) | (interrupted << 32);

        out.blocked  = blocked;
        out.flags    = alt_stack ? signal_context_alt_stack : 0;
        out.fault_pc = 0;

        // The handler runs on the same FPU file, so the interrupted image
        // must ride with the context or handler FP writes clobber it.
        astia_sparc_capture_signal_fp(&out.fp);
    }

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        return frame == nullptr ? 0 : frame->sp;
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        frame->pc  = static_cast<u32>(handler);
        frame->npc = static_cast<u32>(handler + 4);
        frame->sp  = static_cast<u32>(stack);

        // Pre-RETT PSR: RETT is privileged, so S stays 1; PS=0 makes it
        // return to user; ET must be 0 (RETT re-enables traps); PIL 0 so the
        // handler runs with interrupts open; EF clear (no FPU ownership).
        // CWP stays the trap window's.
        frame->psr = (frame->psr & ~(0x20u | 0x40u | 0xf00u | 0x1000u)) | 0x80u;

        frame->o[0] = static_cast<u32>(signo);
        frame->o[1] = static_cast<u32>(info);
        frame->o[2] = static_cast<u32>(context);
        frame->o[3] = 0;
        frame->o[4] = 0;
        frame->o[5] = 0;

        // The handler returns through `ret` (%i7 + 8).
        frame->user_o7 = static_cast<u32>(restorer - 8);
    }

    bool register_user_fault_handler(user_fault_handler handler) {
        if (handler == nullptr)
            return false;

        user_fault_hook = handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        if (handler == nullptr)
            return false;

        user_fault_signal_hook = handler;

        return true;
    }

    bool offer_user_fault(u64 addr, bool write) {
        return user_fault_hook != nullptr && user_fault_hook(addr, write);
    }

    bool offer_user_fault_signal(interrupt_frame* frame, u64 addr, u64 error) {
        return user_fault_signal_hook != nullptr &&
               user_fault_signal_hook(frame, addr, error);
    }

    usz signal_context_bytes() {
        return sizeof(signal_context);
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<signal_context*>(storage);

        out            = signal_context{};
        out.image.mode = static_cast<u64>(return_mode::ordinary);

        for (u32 index = 0; index < 6; ++index) {
            out.image.o[index] = frame.o[index];
        }

        out.image.pc  = frame.pc;
        out.image.npc = frame.npc;
        // EF and PIL are kernel-owned (see capture_signal_context): the
        // fault may have happened with the FPU enabled, and sigreturn
        // rejects a context that carries either bit.
        out.image.psr = frame.psr & ~(0x1000u | 0xf00u);
        out.image.sp  = frame.sp;
        out.image.o7  = frame.user_o7;

        for (u32 index = 0; index < 8; ++index) {
            out.image.l[index] = frame.user_l[index];
            out.image.i[index] = frame.user_i[index];
        }

        out.image.tp = frame.y;

        out.blocked  = blocked;
        out.flags    = (alt_stack ? signal_context_alt_stack : 0) | signal_context_fault;
        out.fault_pc = frame.pc;

        astia_sparc_capture_signal_fp(&out.fp);
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& in = *static_cast<const signal_context*>(storage);

        // The saved PSR is written back before RETT, so it must describe a
        // return to user: supervisor mode now (RETT is privileged), PS=0
        // (RETT restores S from it), ET=0 (RETT requires traps off), and a
        // CWP that names an implemented window.
        const u64 psr = in.image.psr;

        const bool psr_valid = (psr & 0x80u) != 0 && (psr & 0x40u) == 0 &&
                               (psr & 0x20u) == 0 && (psr & 0xf00u) == 0 &&
                               (psr & 0x1000u) == 0 && (psr & 0x1fu) < 8;

        // A resumed image must return to user mode at addresses inside the
        // user image: never below the image base (the kernel's low identity
        // map and heap live there) and never above the user address limit.
        // nPC is validated like PC: it is restored verbatim, so a user-crafted
        // context could otherwise resume at an arbitrary address.
        const auto in_user_image = [](u64 address) {
            return address >= user_layout_policy::image_base &&
                   address < user_layout_policy::address_limit &&
                   user_layout_policy::is_canonical(address);
        };

        const bool address_valid = in_user_image(in.image.pc) &&
                                   in_user_image(in.image.npc) &&
                                   in_user_image(in.image.sp);

        state.valid  = address_valid && psr_valid;
        state.faults = state.valid && (in.flags & signal_context_fault) != 0 &&
                       in.image.pc == in.fault_pc;
        state.blocked   = static_cast<u32>(in.blocked);
        state.alt_stack = (in.flags & signal_context_alt_stack) != 0;

        return state;
    }
} // namespace astia::arch
