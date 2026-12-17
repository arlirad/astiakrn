#include <astia/arch/interrupts.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/hw/uart16550.hpp>

#include "board.hpp"
#include "interrupts.hpp"

// Interrupt dispatch for the generic i686 kernel (M1).  isrs.S saved the
// 32-bit register frame and calls here; the architecture services the
// vector (timer, line bindings, fault resolvers) and this layer owns the
// diagnostics.

extern "C" astia::i64 astia_syscall_dispatch(astia::u64 nr, astia::u64 a0, astia::u64 a1,
                                             astia::u64 a2, astia::u64 a3, astia::u64 a4,
                                             astia::u64                   a5,
                                             astia::arch::syscall_return* image);

namespace {
    using namespace astia::plat::i686_pc;

    astia::hw::uart16550 console{com1_base, 0, astia::hw::uart_access::port_byte};
    bool                 console_ready = false;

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
    using namespace astia::arch::i686;

    ensure_console();

    if (frame->vector < 32) {
        if (frame->vector == 14) {
            astia::u32 cr2 = 0;

            asm volatile("movl %%cr2, %0" : "=r"(cr2));

            console.write("page fault: cr2=0x");
            console.write_hex(cr2, 8);
            console.write(" error=0x");
            console.write_hex(frame->error, 8);
            console.write(" eip=0x");
            console.write_hex(frame->eip, 8);
            console.write(" cs=0x");
            console.write_hex(frame->cs, 4);

            if (interrupts::handle_page_fault(frame)) {
                console.write_line(" handled");

                return;
            }

            console.write_line(" fatal");
        }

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

        if ((frame->cs & 3u) != 0) {
            console.write(" esp_user=0x");
            console.write_hex(frame->esp_user, 8);
            console.write(" ss_user=0x");
            console.write_hex(frame->ss_user, 4);
        }

        if (frame->vector == 14) {
            astia::u32 cr2 = 0;

            asm volatile("movl %%cr2, %0" : "=r"(cr2));

            console.write(" cr2=0x");
            console.write_hex(cr2, 8);
        }

        console.write_line("");
        console.write_line("ASTIA I686 PC BOOT: EXCEPTION HALT");
        halt();
    }

    if (frame->vector == 3) {
        ++interrupts::breakpoint_count();

        return;
    }

    if (frame->vector == 0x80) {
        astia::arch::syscall_return image{};

        // The CPU pushes SS:ESP only on a ring transition; the pushal slot is
        // the ring-0 entry stack there, so the caller's stack pointer is
        // esp_user.  A kernel-mode trap has no SS:ESP and uses the slot.
        const bool from_user = (frame->cs & 3u) != 0;

        // The return image starts as the interrupted caller: fork copies it
        // into the child, and execve redirects it to the new image.
        image.capture(frame->eip, from_user ? frame->esp_user : frame->esp,
                      frame->eflags);

        const astia::i64 result =
            astia_syscall_dispatch(frame->eax, frame->ebx, frame->ecx, frame->edx,
                                   frame->esi, frame->edi, frame->ebp, &image);

        // Ordinary returns may have been redirected (execve's resume point).
        // iret takes the ring-3 stack pointer from the SS:ESP pair, not from
        // the pushal slot, so a redirected stack must land in esp_user.
        // The signal and sigreturn frames are the M5 signal work (#407).
        if (image.mode() == astia::arch::return_mode::ordinary) {
            frame->eip    = static_cast<astia::u32>(image.instruction_pointer());
            frame->eflags = static_cast<astia::u32>(image.flags());

            if (from_user)
                frame->esp_user = static_cast<astia::u32>(image.stack_pointer());
            else
                frame->esp = static_cast<astia::u32>(image.stack_pointer());
        }

        frame->eax = static_cast<astia::u32>(result);

        return;
    }

    if (frame->vector >= interrupts::irq_vector_base &&
        frame->vector < interrupts::irq_vector_base + 16) {
        interrupts::service_irq(frame->vector);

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
