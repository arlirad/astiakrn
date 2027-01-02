#include <astia/api/signal.h>
#include <astia/arch/context.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/atomic.hpp>
#include <astia/dbg/panic_report.hpp>

#include "context.hpp"
#include "irq.hpp"
#include "page_map_policy.hpp"
#include "panic_format.hpp"

// Architecture hooks the generic kernel graph expects but the AArch64
// bring-up stage had not needed yet.  The panic/MMIO paths are complete; the
// IRQ/vector tables and the user-context builders are deliberate bring-up
// placeholders until the GIC SPI router and EL0 entry land.
namespace astia::proc {
    /// src/proc/proc.cpp: exits the current thread when a signal marked it.
    /// Weak: the bring-up image links this arch library without the process
    /// layer.
    void terminate_current_if_killed() __attribute__((weak));
}

namespace astia::arch {
    const char* panic_arch_name() {
        return "aarch64";
    }

    u64 panic_address_space_root() {
        u64 value = 0;

        __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(value));

        return value;
    }

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        aarch64::exception_frame value{};

        if (frame != nullptr)
            value = *static_cast<const aarch64::exception_frame*>(frame);

        aarch64::format_panic_registers(value, value.x[29], panic_address_space_root(), 0,
                                        sink, context);
    }

    namespace platform {
        void debug_exit(u32 status) {
            (void) status;

            register u64 x0 asm("x0") = 0x84000008ULL; // PSCI SYSTEM_OFF

            __asm__ volatile("hvc #0" : "+r"(x0) : : "memory");

            while (true) {
                __asm__ volatile("wfi");
            }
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

        constexpr usz max_irq_routes = 256;

        struct irq_route {
            irq_handler        handler   = nullptr;
            irq_callback*      callbacks = nullptr;
            irq_callback_enter enter     = nullptr;
            irq_callback_leave leave     = nullptr;
            void*              context   = nullptr;
            bool               used      = false;
            bool               masked    = false;
        };

        irq_route irq_routes[max_irq_routes]{};
        u32       irq_dispatch_depth = 0;

        // Dispatch runs on every CPU the GIC targets while registration and
        // teardown run in process context on the boot CPU, so the depth guard,
        // the mask flag, and the callback links are accessed atomically.
        [[nodiscard]] u32 dispatch_depth_value() {
            return astia::atomic_ref<u32>(irq_dispatch_depth)
                .load(astia::memory_order::acquire);
        }

        void enter_line_dispatch() {
            (void) astia::atomic_ref<u32>(irq_dispatch_depth)
                .fetch_add(1, astia::memory_order::acq_rel);
        }

        void leave_line_dispatch() {
            (void) astia::atomic_ref<u32>(irq_dispatch_depth)
                .fetch_sub(1, astia::memory_order::release);
        }

        [[nodiscard]] irq_callback* callback_head(irq_route& route) {
            return astia::atomic_ref<irq_callback*>(route.callbacks)
                .load(astia::memory_order::acquire);
        }

        [[nodiscard]] irq_callback* callback_next(irq_callback& node) {
            return astia::atomic_ref<irq_callback*>(node.next).load(
                astia::memory_order::acquire);
        }

        void publish_next(irq_callback& node, irq_callback* value) {
            astia::atomic_ref<irq_callback*>(node.next).store(
                value, astia::memory_order::release);
        }

        void publish_head(irq_route& route, irq_callback* value) {
            astia::atomic_ref<irq_callback*>(route.callbacks)
                .store(value, astia::memory_order::release);
        }

        [[nodiscard]] bool line_masked(irq_route& route) {
            return astia::atomic_ref<bool>(route.masked)
                .load(astia::memory_order::acquire);
        }

        void set_line_masked(irq_route& route, bool value) {
            astia::atomic_ref<bool>(route.masked)
                .store(value, astia::memory_order::release);
        }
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
        if (mapped_bytes == 0 ||
            (base & (aarch64::page_map_policy::page_size - 1)) != 0 ||
            (mapped_bytes & (aarch64::page_map_policy::page_size - 1)) != 0)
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
        if (handler == nullptr || irq_routes[irq].used)
            return false;

        irq_routes[irq] = {handler, nullptr, enter, leave, context, true};

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (callback.handler == nullptr || callback_next(callback) != nullptr)
            return false;

        irq_route& route = irq_routes[irq];

        irq_callback* node = callback_head(route);

        if (node == nullptr) {
            publish_head(route, &callback);

            return true;
        }

        while (node != nullptr) {
            if (node == &callback)
                return false;

            irq_callback* next = callback_next(*node);
            if (next == nullptr) {
                publish_next(*node, &callback);

                return true;
            }

            node = next;
        }

        return false;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        if (dispatch_depth_value() != 0)
            return false;

        irq_route& route = irq_routes[irq];

        if (callback_head(route) == &callback) {
            publish_head(route, callback_next(callback));
            publish_next(callback, nullptr);

            return true;
        }

        for (irq_callback* node = callback_head(route); node != nullptr;
             node               = callback_next(*node)) {
            if (callback_next(*node) != &callback)
                continue;

            publish_next(*node, callback_next(callback));
            publish_next(callback, nullptr);

            return true;
        }

        return false;
    }

    bool mask_irq_handler(u8 irq) {
        irq_route& route = irq_routes[irq];

        if (!route.used && callback_head(route) == nullptr)
            return false;

        set_line_masked(route, true);

        return true;
    }

    bool unmask_irq_handler(u8 irq) {
        irq_route& route = irq_routes[irq];

        if (!route.used && callback_head(route) == nullptr)
            return false;

        set_line_masked(route, false);

        return true;
    }

    bool unregister_irq_handler(u8 irq) {
        if (!irq_routes[irq].used || dispatch_depth_value() != 0)
            return false;

        irq_routes[irq] = {};

        return true;
    }

    bool route_gsi(u8 irq, u64 ioapic_base, u8 gsi) {
        (void) irq;
        (void) ioapic_base;
        (void) gsi;

        // AArch64 has no IOAPIC: PCI legacy INTx routing is not available.
        return false;
    }

    namespace aarch64::irq {
        void dispatch_line(u8 line) {
            irq_route& route = irq_routes[line];

            if (line_masked(route))
                return;

            if (route.enter != nullptr && !route.enter(route.context))
                return;

            enter_line_dispatch();

            if (route.handler != nullptr)
                route.handler();

            for (irq_callback* node = callback_head(route); node != nullptr;
                 node               = callback_next(*node)) {
                if (node->handler != nullptr)
                    node->handler(node->context);
            }

            leave_line_dispatch();

            if (route.leave != nullptr)
                route.leave(route.context);
        }
    } // namespace aarch64::irq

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
        return false;
    }

    namespace {
        /// The user image a forked child resumes from.  Mirrors
        /// syscall_return::layout exactly so the two can be copied opaquely.
        struct user_image {
            u64 mode;
            u64 x[6];
            u64 elr;
            u64 spsr;
            u64 sp;
            u64 callee[10];
            u64 x29;
            u64 x30;
            u64 tpidr;
        };

        static_assert(sizeof(user_image) <= max_user_context_bytes);

        extern "C" i64 astia_syscall_dispatch(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3,
                                              u64 a4, u64 a5, syscall_return* image)
            __attribute__((weak));
        extern "C" void astia_reschedule_if_needed() __attribute__((weak));

        extern "C" void astia_aarch64_user_fork_bootstrap();

        /// Saved signal context handed to a handler and back through
        /// sigreturn.  `image` is the syscall_return prefix the entry restores;
        /// the trailing fields describe what restoring it implies.
        struct signal_context {
            user_image image;
            u64        blocked;
            u64        flags; // bit 0: alt stack, bit 1: fault
            u64        fault_elr;

            /// FPSIMD image the handler may clobber; sigreturn reinstalls it.
            /// Offsets are pinned below and consumed by context.S.
            struct fp_image {
                u64 fpsr;
                u64 fpcr;
                u64 q[32][2];
            };

            alignas(16) fp_image fp;
        };

        static_assert(sizeof(signal_context) <= max_signal_context_bytes);
        static_assert(sizeof(signal_context) == sizeof(astia_aarch64_signal_context_t));

        // user_image is restored by context.S (USER_*): pin every offset the
        // assembly names, so a field move fails here instead of drifting.
        static_assert(__builtin_offsetof(user_image, mode) == 0x00);
        static_assert(__builtin_offsetof(user_image, x[0]) == 0x08); // USER_X0
        static_assert(__builtin_offsetof(user_image, x[5]) == 0x30);
        static_assert(__builtin_offsetof(user_image, elr) == 0x38);       // USER_ELR
        static_assert(__builtin_offsetof(user_image, spsr) == 0x40);      // USER_SPSR
        static_assert(__builtin_offsetof(user_image, sp) == 0x48);        // USER_SP
        static_assert(__builtin_offsetof(user_image, callee[0]) == 0x50); // USER_CALLEE
        static_assert(__builtin_offsetof(user_image, callee[9]) == 0x98);
        static_assert(__builtin_offsetof(user_image, x29) == 0xa0); // USER_X29
        static_assert(__builtin_offsetof(user_image, x30) == 0xa8); // USER_X30
        static_assert(__builtin_offsetof(user_image, tpidr) == 0xb0);
        static_assert(sizeof(user_image) == 0xb8);

        // ... and the public signal-context ABI against it, field by field:
        // the userspace sigreturn trampoline reads this exact layout.
        static_assert(__builtin_offsetof(signal_context, image.mode) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, mode));
        static_assert(__builtin_offsetof(signal_context, image.x[0]) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, x0));
        static_assert(__builtin_offsetof(signal_context, image.x[5]) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, x5));
        static_assert(__builtin_offsetof(signal_context, image.elr) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, elr));
        static_assert(__builtin_offsetof(signal_context, image.spsr) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, spsr));
        static_assert(__builtin_offsetof(signal_context, image.sp) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, sp));
        static_assert(__builtin_offsetof(signal_context, image.callee[0]) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, x19));
        static_assert(__builtin_offsetof(signal_context, image.callee[9]) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, x28));
        static_assert(__builtin_offsetof(signal_context, image.x29) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, x29));
        static_assert(__builtin_offsetof(signal_context, image.x30) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, x30));
        static_assert(__builtin_offsetof(signal_context, image.tpidr) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, tpidr));
        static_assert(__builtin_offsetof(signal_context, blocked) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, blocked));
        static_assert(__builtin_offsetof(signal_context, flags) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, flags));
        static_assert(__builtin_offsetof(signal_context, fault_elr) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, fault_elr));
        static_assert(__builtin_offsetof(signal_context, fp.fpsr) == 0xd0);
        static_assert(__builtin_offsetof(signal_context, fp.fpcr) == 0xd8);
        static_assert(__builtin_offsetof(signal_context, fp.q) == 0xe0);
        static_assert(__builtin_offsetof(signal_context, fp.q[31]) == 0x2d0);
        static_assert(sizeof(signal_context) == 0x2e0);
        static_assert(__builtin_offsetof(signal_context, fp.fpsr) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, fpsr));
        static_assert(__builtin_offsetof(signal_context, fp.fpcr) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, fpcr));
        static_assert(__builtin_offsetof(signal_context, fp.q[31]) ==
                      __builtin_offsetof(astia_aarch64_signal_context_t, q[31]));

        constexpr u64 signal_context_alt_stack = 1u << 0;
        constexpr u64 signal_context_fault     = 1u << 1;

        user_fault_handler        user_fault_hook        = nullptr;
        user_fault_signal_handler user_fault_signal_hook = nullptr;

        [[nodiscard]] constexpr u64 exception_class(u64 esr) {
            return (esr >> 26) & 0x3f;
        }

        constexpr u64 ec_svc64 = 0x15;
    } // namespace

    void syscall_entry_capture(syscall_return& image, const u64* args, u64 elr, u64 spsr,
                               u64 sp, const u64* callee, u64 fp, u64 lr) {
        auto& out = image.raw_;

        out.mode = static_cast<u64>(return_mode::ordinary);

        for (u32 i = 0; i < 6; ++i) {
            out.x[i] = args[i];
        }

        out.elr  = elr;
        out.spsr = spsr;
        out.sp   = sp;

        for (u32 i = 0; i < 10; ++i) {
            out.callee[i] = callee[i];
        }

        out.x29 = fp;
        out.x30 = lr;
    }

    void syscall_entry_return(syscall_return& image, u64* args, u64& elr, u64& spsr,
                              u64& sp, u64* callee, u64& fp, u64& lr, i64 result) {
        const return_mode mode = image.mode();

        if (mode == return_mode::ordinary) {
            // The image is normally identical to the saved frame, but execve
            // rewrites its resume point; apply it instead of assuming the
            // syscall returns to the instruction after the SVC.
            args[0] = static_cast<u64>(result);

            for (u32 i = 1; i < 6; ++i) {
                args[i] = image.raw_.x[i];
            }

            for (u32 i = 0; i < 10; ++i) {
                callee[i] = image.raw_.callee[i];
            }

            elr  = image.raw_.elr;
            spsr = image.raw_.spsr;
            sp   = image.raw_.sp;
            fp   = image.raw_.x29;
            lr   = image.raw_.x30;

            return;
        }

        // signal and sigreturn both replace the interrupted image: the entry
        // resumes at the handler (or the saved frame) with the caller-saved
        // arguments from the image.  A signal handler starts with x0 = signo;
        // sigreturn restores the interrupted return value.
        for (u32 i = 1; i < 6; ++i) {
            args[i] = image.raw_.x[i];
        }

        args[0] =
            mode == return_mode::signal ? image.raw_.x[0] : static_cast<u64>(result);

        for (u32 i = 0; i < 10; ++i) {
            callee[i] = image.raw_.callee[i];
        }

        elr  = image.raw_.elr;
        spsr = image.raw_.spsr;
        sp   = image.raw_.sp;
        fp   = image.raw_.x29;
        lr   = image.raw_.x30;
    }

    u64 user_resume_flags() {
        return 0; // EL0t, all interrupts open
    }

    usz user_context_bytes() {
        return sizeof(user_image);
    }

    u64 user_context::stack_pointer() const noexcept {
        return static_cast<const user_image*>(data())->sp;
    }

    user_context caller_image(const syscall_return& image, u64 x0, u64 x1, u64 x2, u64 x3,
                              u64 x4, u64 x5, u64 fs_base) {
        user_context result;

        auto& out = *static_cast<user_image*>(result.data());

        out.mode = static_cast<u64>(return_mode::ordinary);
        out.x[0] = x0;
        out.x[1] = x1;
        out.x[2] = x2;
        out.x[3] = x3;
        out.x[4] = x4;
        out.x[5] = x5;
        out.elr  = image.raw_.elr;
        out.spsr = image.raw_.spsr;
        out.sp   = image.raw_.sp;

        for (u32 i = 0; i < 10; ++i) {
            out.callee[i] = image.raw_.callee[i];
        }

        out.x29   = image.raw_.x29;
        out.x30   = image.raw_.x30;
        out.tpidr = fs_base;

        return result;
    }

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        if (value == nullptr || image == nullptr || kernel_stack_top < sizeof(user_image))
            return false;

        constexpr usz slot_bytes = (sizeof(user_image) + 15) & ~usz{15};

        auto* slot = reinterpret_cast<user_image*>(kernel_stack_top - slot_bytes);

        *slot = *static_cast<const user_image*>(image->data());

        // The child returns 0 from fork() and resumes at the parent's ELR.
        slot->mode = static_cast<u64>(return_mode::ordinary);
        slot->x[0] = 0;

        *value = context{};

        value->x19   = reinterpret_cast<u64>(slot);
        value->lr    = reinterpret_cast<u64>(&astia_aarch64_user_fork_bootstrap);
        value->sp    = reinterpret_cast<u64>(slot);
        value->daif  = 0x3c0; // D, A, I, F masked until the user trampoline.
        value->tpidr = slot->tpidr;

        // The child resumes as if fork() returned in it, so it must inherit
        // the parent's live FPSIMD image rather than a zeroed one.
        astia_aarch64_context_snapshot_fp(value);

        return true;
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<signal_context*>(storage);

        out            = signal_context{};
        out.image.mode = static_cast<u64>(return_mode::ordinary);

        for (u32 i = 0; i < 6; ++i) {
            out.image.x[i] = image.raw_.x[i];
        }

        out.image.x[0] = static_cast<u64>(result);
        out.image.elr  = image.raw_.elr;
        out.image.spsr = image.raw_.spsr;
        out.image.sp   = image.raw_.sp;

        for (u32 i = 0; i < 10; ++i) {
            out.image.callee[i] = image.raw_.callee[i];
        }

        out.image.x29 = image.raw_.x29;
        out.image.x30 = image.raw_.x30;
        out.blocked   = blocked;
        out.flags     = alt_stack ? signal_context_alt_stack : 0;
        out.fault_elr = 0;

        astia_aarch64_capture_signal_fp(&out);
    }

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        return frame == nullptr ? 0 : frame->sp_el0;
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        frame->elr_el1  = handler;
        frame->sp_el0   = stack;
        frame->spsr_el1 = 0; // EL0t, all interrupts open.

        frame->x[0] = signo;
        frame->x[1] = info;
        frame->x[2] = context;
        frame->x[3] = 0;
        frame->x[4] = 0;
        frame->x[5] = 0;

        for (u32 i = 19; i <= 29; ++i) {
            frame->x[i] = 0;
        }

        // The handler returns with `ret`, so LR must hold the restorer.
        frame->x[30] = restorer;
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

        for (u32 i = 0; i < 6; ++i) {
            out.image.x[i] = frame.x[i];
        }

        out.image.elr  = frame.elr_el1;
        out.image.spsr = frame.spsr_el1;
        out.image.sp   = frame.sp_el0;

        for (u32 i = 0; i < 10; ++i) {
            out.image.callee[i] = frame.x[19 + i];
        }

        out.image.x29 = frame.x[29];
        out.image.x30 = frame.x[30];
        out.blocked   = blocked;
        out.flags     = (alt_stack ? signal_context_alt_stack : 0) | signal_context_fault;
        out.fault_elr = frame.elr_el1;

        astia_aarch64_capture_signal_fp(&out);
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& in = *static_cast<const signal_context*>(storage);

        // A resumed image must return to EL0t at a canonical user address.
        state.valid = in.image.elr != 0 && in.image.sp != 0 &&
                      (in.image.spsr & 0x1ful) == 0 &&
                      in.image.elr < user_layout_policy::address_limit &&
                      in.image.sp < user_layout_policy::address_limit &&
                      user_layout_policy::is_canonical(in.image.elr) &&
                      user_layout_policy::is_canonical(in.image.sp);
        state.faults = state.valid && (in.flags & signal_context_fault) != 0 &&
                       in.image.elr == in.fault_elr;
        state.blocked   = static_cast<u32>(in.blocked);
        state.alt_stack = (in.flags & signal_context_alt_stack) != 0;

        return state;
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->tpidr = fs_base;
    }

    void context_activate_fs_base(const context* value, syscall_return&) {
        if (value == nullptr)
            return;

        // TPIDR_EL0 holds the user thread pointer.  Only a thread resuming
        // its own saved frame (execve) may write it; another thread's TLS is
        // installed when its context is switched in.
        __asm__ volatile("msr tpidr_el0, %0" : : "r"(value->tpidr) : "memory");
    }

    /// A lower-EL fault the syscall path did not take.  Give the process
    /// layer a chance to repair it (lazy stack, CoW) and then to turn it into
    /// a signal; an unhandled fault is fatal for the kernel only because the
    /// boot stage has no process to kill.
    void handle_lower_fault(interrupt_frame* frame) {
        const u64  far   = frame->far_el1;
        const bool write = ((frame->esr_el1 >> 6) & 1u) != 0;

        if (user_fault_hook != nullptr && user_fault_hook(far, write))
            return;

        // A fatal fault signal only marks the thread for kill.  Nothing else
        // on the way back to EL0 acts on that mark, so without this the
        // faulting instruction is retried forever.
        if (user_fault_signal_hook != nullptr &&
            user_fault_signal_hook(frame, far, frame->esr_el1)) {
            if (astia::proc::terminate_current_if_killed != nullptr)
                astia::proc::terminate_current_if_killed();

            return;
        }

        astia::arch::platform::debug_exit(1);
    }

    /// Lower-EL synchronous exception: SVC or fault.  The trampoline in
    /// exception.S saved the frame and calls this with the frame pointer; the
    /// exit path rewrites the frame in place.
    extern "C" void astia_aarch64_lower_sync_entry(interrupt_frame* frame) {
        if (frame == nullptr)
            return;

        if (exception_class(frame->esr_el1) != ec_svc64) {
            handle_lower_fault(frame);

            return;
        }

        if (astia_syscall_dispatch == nullptr)
            return;

        u64 args[6] = {frame->x[0], frame->x[1], frame->x[2],
                       frame->x[3], frame->x[4], frame->x[5]};

        u64 callee[10] = {frame->x[19], frame->x[20], frame->x[21], frame->x[22],
                          frame->x[23], frame->x[24], frame->x[25], frame->x[26],
                          frame->x[27], frame->x[28]};

        u64 fp   = frame->x[29];
        u64 lr   = frame->x[30];
        u64 elr  = frame->elr_el1;
        u64 spsr = frame->spsr_el1;
        u64 sp   = frame->sp_el0;

        syscall_return image{};

        syscall_entry_capture(image, args, elr, spsr, sp, callee, fp, lr);

        const u64 number = frame->x[8];
        const i64 result = astia_syscall_dispatch(number, args[0], args[1], args[2],
                                                  args[3], args[4], args[5], &image);

        // A blocking syscall may have asked for a reschedule while it ran.
        // Switch only at this boundary, never inside interrupt dispatch.
        if (astia_reschedule_if_needed != nullptr)
            astia_reschedule_if_needed();

        syscall_entry_return(image, args, elr, spsr, sp, callee, fp, lr, result);

        for (u32 i = 0; i < 6; ++i) {
            frame->x[i] = args[i];
        }

        for (u32 i = 0; i < 10; ++i) {
            frame->x[19 + i] = callee[i];
        }

        frame->x[29]    = fp;
        frame->x[30]    = lr;
        frame->elr_el1  = elr;
        frame->spsr_el1 = spsr;
        frame->sp_el0   = sp;
    }
} // namespace astia::arch
