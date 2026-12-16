#include "irq.hpp"

#include <astia/hw/uart16550.hpp>

#include "board.hpp"
#include "pic.hpp"
#include "interrupts.hpp"

// Interrupt dispatch body for the i686 bring-up stage.  isr_common
// (src/arch/i686/irq/isrs.S) saved the register frame and calls here; this
// layer owns the console and the device policy, mirroring the other 32-bit
// port's boot/plat split.
//
// Only the PIT (IRQ0) is unmasked, so any other PIC line is a diagnostic,
// and a CPU exception is fatal: print the frame over COM1 and halt.

namespace astia::boot::i686::pc::irq {
    u32 timer_ticks = 0;
} // namespace astia::boot::i686::pc::irq

namespace {
    using namespace astia::plat::i686_pc;

    // COM1 through the shared NS16550 driver, port I/O policy.
    astia::hw::uart16550 console{com1_base, 0, astia::hw::uart_access::port_byte};
    bool                  console_ready = false;

    void ensure_console() {
        if (console_ready)
            return;

        console.initialize(com1_clock);

        console_ready = true;
    }

    [[noreturn]] void halt() {
        while (true) {
            asm volatile("cli; hlt");
        }
    }

    const char* exception_name(astia::u32 vector) {
        switch (vector) {
        case 0:
            return "#DE divide error";
        case 1:
            return "#DB debug";
        case 2:
            return "NMI";
        case 3:
            return "#BP breakpoint";
        case 4:
            return "#OF overflow";
        case 5:
            return "#BR bound range";
        case 6:
            return "#UD invalid opcode";
        case 7:
            return "#NM device not available";
        case 8:
            return "#DF double fault";
        case 10:
            return "#TS invalid TSS";
        case 11:
            return "#NP segment not present";
        case 12:
            return "#SS stack fault";
        case 13:
            return "#GP general protection";
        case 14:
            return "#PF page fault";
        case 16:
            return "#MF x87 floating point";
        case 17:
            return "#AC alignment check";
        case 18:
            return "#MC machine check";
        case 19:
            return "#XM SIMD floating point";
        default:
            return "reserved";
        }
    }
} // namespace

extern "C" void astia_i686_interrupt_dispatch(astia::arch::i686::interrupt_frame* frame) {
    using namespace astia::boot::i686::pc;
    using namespace astia::arch::i686;

    ensure_console();

    if (frame->vector < 32) {
        console.write("exception: ");
        console.write(exception_name(frame->vector));
        console.write(" vector=0x");
        console.write_hex(frame->vector, 2);
        console.write(" error=0x");
        console.write_hex(frame->error, 8);
        console.write(" eip=0x");
        console.write_hex(frame->eip, 8);
        console.write(" cs=0x");
        console.write_hex(frame->cs, 4);
        console.write(" eflags=0x");
        console.write_hex(frame->eflags, 8);
        console.write_line("");
        console.write_line("ASTIA I686 PC BOOT: EXCEPTION HALT");
        halt();
    }

    if (frame->vector >= pic::irq_base && frame->vector < pic::irq_base + 16) {
        const astia::u32 line = frame->vector - pic::irq_base;
        if (line == 0) {
            ++irq::timer_ticks;

            console.write("irq: timer=0x20 tick=0x");
            console.write_hex(irq::timer_ticks, 8);
            console.write_line("");

            pic::eoi(frame->vector);

            return;
        }

        if (line == 7) {
            // Spurious master IRQ: the PIC never latched it, so an EOI
            // would clear somebody else's in-service bit.
            console.write_line("irq: spurious=0x27");

            return;
        }

        if (line == 15) {
            // Spurious slave IRQ: still EOI the master cascade.
            console.write_line("irq: spurious=0x2f");
            pic::eoi(pic::irq_base);

            return;
        }

        console.write("irq: unexpected=0x");
        console.write_hex(frame->vector, 2);
        console.write_line("");

        pic::eoi(frame->vector);

        return;
    }

    if (frame->vector == 0x42) {
        console.write("int: vector=0x42 eip=0x");
        console.write_hex(frame->eip, 8);
        console.write(" cs=0x");
        console.write_hex(frame->cs, 4);
        console.write(" eflags=0x");
        console.write_hex(frame->eflags, 8);
        console.write_line("");
        console.write_line("ASTIA I686 PC BOOT: INT DISPATCHED");

        return;
    }

    console.write("interrupt: unexpected vector=0x");
    console.write_hex(frame->vector, 2);
    console.write_line("");
}
