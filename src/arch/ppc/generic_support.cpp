// ppc32 contract implementations that are not part of the CPU/context core:
// IRQ routing bookkeeping, signal/syscall image marshalling, entropy,
// PCI config space and port I/O.
//
// M1 honesty: the PCI host, entropy source, wall clock and user-mode entry are
// not wired on ppce500 yet.  Each stub below says so by refusing (all-ones
// config reads, no entropy words, invalid routes) instead of pretending.
#include <astia/arch/entropy.hpp>
#include <astia/arch/exception_frame.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/io.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>
#include <astia/dbg/panic_report.hpp>

#include "cpu.hpp"
#include "timer.hpp"
#include "user_image.hpp"

namespace astia::arch {
    namespace {
        constexpr usz max_irq_routes = 64;

        struct irq_route {
            irq_handler        handler   = nullptr;
            irq_callback*      callbacks = nullptr;
            irq_callback_enter enter     = nullptr;
            irq_callback_leave leave     = nullptr;
            void*              context   = nullptr;
            bool               used      = false;
        };

        irq_route irq_routes[max_irq_routes]{};

        irq_route* route_for(u8 irq) {
            return irq < max_irq_routes ? &irq_routes[irq] : nullptr;
        }

        // Saved signal context handed to a handler and back through
        // sigreturn.  `image` is the 22-word syscall_return prefix the entry
        // restores; the trailing fields describe what restoring it implies.
        struct signal_context {
            ppc::user_image image;
            u32             blocked;
            u32             flags; // bit 0: alt stack, bit 1: fault
            u32             fault_srr0;
        };

        static_assert(sizeof(signal_context) <= max_signal_context_bytes);
        static_assert(sizeof(signal_context) == sizeof(astia_ppc_signal_context_t));
        static_assert(__builtin_offsetof(signal_context, blocked) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, blocked));
        static_assert(__builtin_offsetof(signal_context, flags) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, flags));
        static_assert(__builtin_offsetof(signal_context, fault_srr0) ==
                      __builtin_offsetof(astia_ppc_signal_context_t, fault_srr0));

        constexpr u32 signal_context_alt_stack = 1u << 0;
        constexpr u32 signal_context_fault     = 1u << 1;
    } // namespace

    // ---- IRQ routing -----------------------------------------------------

    bool register_irq_handler(u8 irq, irq_handler handler) {
        return register_irq_handler(irq, handler, nullptr, nullptr, nullptr);
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        irq_route* route = route_for(irq);

        if (route == nullptr || handler == nullptr || route->used)
            return false;

        *route = {handler, nullptr, enter, leave, context, true};

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        irq_route* route = route_for(irq);

        if (route == nullptr || callback.handler == nullptr || callback.next != nullptr)
            return false;

        irq_callback*& head = route->callbacks;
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
        irq_route* route = route_for(irq);
        if (route == nullptr)
            return false;

        irq_callback** link = &route->callbacks;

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
        irq_route* route = route_for(irq);

        return route != nullptr && route->used;
    }

    bool unmask_irq_handler(u8 irq) {
        return mask_irq_handler(irq);
    }

    bool unregister_irq_handler(u8 irq) {
        irq_route* route = route_for(irq);

        if (route == nullptr || !route->used)
            return false;

        *route = {};

        return true;
    }

    bool route_gsi(u8, u64, u8) {
        // No IOAPIC on e500; the MPIC owns PCI INTx routing and is not part of
        // this milestone.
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
        return false;
    }

    // ---- Interrupt frame -------------------------------------------------

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        return frame == nullptr ? 0 : frame->interrupted_stack;
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        frame->srr0              = static_cast<u32>(handler);
        frame->interrupted_stack = static_cast<u32>(stack);
        frame->gpr[0]            = static_cast<u32>(signo);
        frame->gpr[1]            = static_cast<u32>(info);
        frame->gpr[2]            = static_cast<u32>(context);
        frame->lr                = static_cast<u32>(restorer);
    }

    // ---- Signal and syscall images --------------------------------------

    usz signal_context_bytes() {
        return sizeof(signal_context);
    }

    void capture_signal_context(void* storage, const syscall_return& image, i64 result,
                                u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<signal_context*>(storage);

        out = {};

        out.image.mode = image.raw_.mode;

        for (u32 index = 0; index < 6; ++index) {
            out.image.gpr[index] = image.raw_.gpr[index];
        }

        out.image.gpr[0] = static_cast<u32>(result);
        out.image.srr0   = image.raw_.srr0;
        out.image.srr1   = image.raw_.srr1;
        out.image.sp     = image.raw_.sp;

        for (u32 index = 0; index < 10; ++index) {
            out.image.callee[index] = image.raw_.callee[index];
        }

        out.image.lr   = image.raw_.lr;
        out.image.cr   = image.raw_.cr;
        out.blocked    = blocked;
        out.flags      = alt_stack ? signal_context_alt_stack : 0;
        out.fault_srr0 = image.raw_.srr0;
    }

    void capture_fault_signal_context(void* storage, const interrupt_frame& frame,
                                      u32 blocked, bool alt_stack) {
        if (storage == nullptr)
            return;

        auto& out = *static_cast<signal_context*>(storage);

        out = {};

        out.image.mode = static_cast<u32>(return_mode::ordinary);

        for (u32 index = 0; index < 6; ++index) {
            out.image.gpr[index] = frame.gpr[index];
        }

        out.image.srr0 = frame.srr0;
        out.image.srr1 = frame.srr1;
        out.image.sp   = frame.interrupted_stack;
        out.image.lr   = frame.lr;
        out.image.cr   = frame.cr;
        out.blocked    = blocked;
        out.flags = signal_context_fault | (alt_stack ? signal_context_alt_stack : 0);
        out.fault_srr0 = frame.srr0;
    }

    signal_restore_state validate_signal_context(const void* storage) {
        signal_restore_state state{};

        if (storage == nullptr)
            return state;

        const auto& saved = *static_cast<const signal_context*>(storage);

        if (saved.image.mode > static_cast<u32>(return_mode::sigreturn))
            return state;

        state.valid     = true;
        state.faults    = (saved.flags & signal_context_fault) != 0;
        state.blocked   = saved.blocked;
        state.alt_stack = (saved.flags & signal_context_alt_stack) != 0;

        return state;
    }

    void syscall_entry_capture(syscall_return& image, const u64* args, u64 srr0, u64 srr1,
                               u64 sp, const u64* callee, u64 lr, u64 cr) {
        auto& out = image.raw_;

        out.mode = static_cast<u32>(return_mode::ordinary);

        for (u32 index = 0; index < 6; ++index) {
            out.gpr[index] = static_cast<u32>(args[index]);
        }

        out.srr0 = static_cast<u32>(srr0);
        out.srr1 = static_cast<u32>(srr1);
        out.sp   = static_cast<u32>(sp);

        for (u32 index = 0; index < 10; ++index) {
            out.callee[index] = static_cast<u32>(callee[index]);
        }

        out.lr = static_cast<u32>(lr);
        out.cr = static_cast<u32>(cr);
    }

    void syscall_entry_return(syscall_return& image, u64* args, u64& srr0, u64& srr1,
                              u64& sp, u64* callee, u64& lr, u64& cr, i64 result) {
        const return_mode mode = image.mode();

        if (mode == return_mode::ordinary) {
            args[0] = static_cast<u64>(result);

            for (u32 index = 1; index < 6; ++index) {
                args[index] = image.raw_.gpr[index];
            }
        }
        else {
            for (u32 index = 1; index < 6; ++index) {
                args[index] = image.raw_.gpr[index];
            }

            args[0] = mode == return_mode::signal ? image.raw_.gpr[0]
                                                  : static_cast<u64>(result);
        }

        for (u32 index = 0; index < 10; ++index) {
            callee[index] = image.raw_.callee[index];
        }

        srr0 = image.raw_.srr0;
        srr1 = image.raw_.srr1;
        sp   = image.raw_.sp;
        lr   = image.raw_.lr;
        cr   = image.raw_.cr;
    }

    // ---- Entropy ---------------------------------------------------------

    u32 hardware_random(u64*, u32) {
        // ppce500 exposes no hardware RNG; the CSPRNG stays unseeded rather
        // than treating the timebase as entropy.
        return 0;
    }

    u64 cycle_counter() {
        return ppc::timer::timebase();
    }

    bool wall_clock(u64&) {
        return false;
    }

    bool set_wall_clock(u64) {
        return false;
    }

    // ---- PCI config space ------------------------------------------------

    u32 pci_config_read32(pci_bdf, u16) {
        // No PCI host bridge is configured for the ppc generic build yet.
        // An absent function reads all ones by the PCI specification.
        return ~u32{0};
    }

    void pci_config_write32(pci_bdf, u16, u32) {}

    void pci_config_write8(pci_bdf, u16, u8) {}

    // ---- Port I/O --------------------------------------------------------

    // e500 has no x86-style port space.  The ppce500 16550 is driven through
    // the callback pio_bus in plat/ppc-e500 instead; this arch-level default
    // reports an absent device.
    u8 pio::read8(u16) {
        return 0xff;
    }

    u16 pio::read16(u16) {
        return 0xffff;
    }

    u32 pio::read32(u16) {
        return 0xffffffff;
    }

    void pio::write8(u16, u8) {}

    void pio::write16(u16, u16) {}

    void pio::write32(u16, u32) {}

    // ---- Panic reporting -------------------------------------------------

    const char* panic_arch_name() {
        return "ppc32";
    }

    u64 panic_address_space_root() {
        // Software-managed TLB: there is no root-table register to report.
        return 0;
    }

    namespace {
        /// One panic line.  The sink treats every call as a complete line
        /// (the dbg log sink appends the newline), so text is assembled here
        /// instead of being emitted character by character.
        class line {
            public:
            void add(const char* text) {
                while (*text != '\0') {
                    add_char(*text++);
                }
            }

            void add_hex(u32 value, u32 digits = 8) {
                for (u32 index = 0; index < digits; ++index) {
                    const u32 shift  = (digits - 1 - index) * 4;
                    const u32 nibble = (value >> shift) & 0xfu;

                    add_char(static_cast<char>(nibble < 10 ? '0' + nibble
                                                           : 'a' + nibble - 10));
                }
            }

            void emit(dbg::sink_fn sink, void* context) const {
                if (_length != 0)
                    sink(context, _text, _length);
            }

            private:
            void add_char(char value) {
                if (_length + 1 < sizeof _text)
                    _text[_length++] = value;
            }

            char _text[192]{};
            u32  _length = 0;
        };
    } // namespace

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        if (sink == nullptr)
            return;

        if (frame != nullptr) {
            const auto& value = *static_cast<const exception_frame*>(frame);

            line registers;

            registers.add("ppc: exception=");
            registers.add_hex(value.exception, 2);
            registers.add(" r1=");
            registers.add_hex(value.interrupted_stack);
            registers.add(" r3=");
            registers.add_hex(value.gpr3);
            registers.emit(sink, context);
        }

        line registers;

        registers.add("ppc: srr0=");
        registers.add_hex(ppc::read_spr<26>());
        registers.add(" srr1=");
        registers.add_hex(ppc::read_spr<27>());
        registers.add(" dar=");
        registers.add_hex(ppc::read_spr<61>());
        registers.add(" dsisr=");
        registers.add_hex(ppc::read_spr<18>());
        registers.emit(sink, context);
    }
} // namespace astia::arch
