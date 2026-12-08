#include <astia/arch/context.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/dbg/panic_report.hpp>

#include "page_map_policy.hpp"
#include "panic_format.hpp"

// Architecture hooks the generic kernel graph expects but the AArch64
// bring-up stage had not needed yet.  The panic/MMIO paths are complete; the
// IRQ/vector tables and the user-context builders are deliberate bring-up
// placeholders until the GIC SPI router and EL0 entry land.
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
            irq_handler        handler = nullptr;
            irq_callback_enter enter   = nullptr;
            irq_callback_leave leave   = nullptr;
            void*              context = nullptr;
            bool               used    = false;
        };

        irq_route irq_routes[max_irq_routes]{};
    } // namespace

    mmio_borrow_status mmio_borrow_status_of(u64 base, u64 mapped_bytes) {
        for (const mmio_reservation& reservation : reservations) {
            if (reservation.used &&
                ranges_overlap(base, mapped_bytes, reservation.base, reservation.size))
                return mmio_borrow_status::generic_owned;
        }

        return mmio_borrow_status::borrowable;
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

        irq_routes[irq] = {handler, enter, leave, context, true};

        return true;
    }

    bool mask_irq_handler(u8 irq) {
        return irq_routes[irq].used;
    }

    bool unmask_irq_handler(u8 irq) {
        return irq_routes[irq].used;
    }

    bool unregister_irq_handler(u8 irq) {
        if (!irq_routes[irq].used)
            return false;

        irq_routes[irq] = {};

        return true;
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
        return false;
    }

    bool context_prepare_user_start(context*, u64, u64, u64, u64, u64, u64) {
        return false;
    }

    bool context_prepare_fork(context*, u64, const user_context*) {
        return false;
    }

    user_context caller_image(const syscall_return&, u64, u64, u64, u64, u64, u64, u64) {
        return user_context{};
    }

    void capture_signal_context(void*, const syscall_return&, i64, u32, bool) {}

    u64 interrupt_stack_pointer(const interrupt_frame*) {
        return 0;
    }

    void interrupt_enter_signal(interrupt_frame*, u64, u64, u64, u64, u64) {}

    bool register_user_fault_handler(user_fault_handler handler) {
        (void) handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        (void) handler;

        return true;
    }

    usz signal_context_bytes() {
        return 0;
    }

    void capture_fault_signal_context(void*, const interrupt_frame&, u32, bool) {}

    signal_restore_state validate_signal_context(const void*) {
        return {};
    }

    u64 user_context::stack_pointer() const noexcept {
        return 0;
    }

    void context_set_fs_base(context*, u64) {}
} // namespace astia::arch
