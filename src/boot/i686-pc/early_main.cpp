#include <astia/common.hpp>

#include <astia/hw/uart16550.hpp>

#include "board.hpp"
#include "gdt.hpp"
#include "interrupts.hpp"
#include "irq.hpp"
#include "paging.hpp"
#include "pic.hpp"
#include "pit.hpp"

// i686 early-boot stage for QEMU `pc` (i440FX + PIIX).
//
// Entered from src/arch/i686/boot/start.S through QEMU's Multiboot1 loader:
// protected mode is already on, the boot magic is in the first argument and
// the Multiboot information pointer in the second.  The stage is
// deliberately self-contained (arch + platform only, not the generic kernel
// graph) and proves, in order: COM1 output, the flat GDT, the IDT, 32-bit
// paging, and a PIT IRQ0 delivered through the IDT and acknowledged through
// the 8259 pair.

namespace {
    using namespace astia;
    using namespace astia::plat::i686_pc;

    constexpr u32 multiboot_boot_magic = 0x2BADB002;

    constexpr u32 multiboot_flag_memory = 1u << 0;
    constexpr u32 multiboot_flag_cmdline = 1u << 2;
    constexpr u32 multiboot_flag_mmap = 1u << 6;

    constexpr u32 timer_proof_ticks = 5;
    constexpr u32 cmdline_print_limit = 64;
    constexpr u32 page_size_4m = 1u << 22;

    // Multiboot1 machine state, as far as the stage reads it (the full
    // structure continues with drives, loader name, framebuffer, ...).
    struct [[gnu::packed]] multiboot_info {
        u32 flags;
        u32 mem_lower;
        u32 mem_upper;
        u32 boot_device;
        u32 cmdline;
        u32 mods_count;
        u32 mods_addr;
        u32 syms[4];
        u32 mmap_length;
        u32 mmap_addr;
    };

    struct [[gnu::packed]] multiboot_mmap_entry {
        u32 size;
        u64 base;
        u64 length;
        u32 type;
    };

    // COM1 is port I/O on x86: the shared NS16550 driver with the PIO
    // register backend and the PC crystal clock (divisor 1 at 115200).
    // COM1 is port I/O on x86: the shared NS16550 driver with the port-byte
    // access policy and the PC crystal clock (divisor 1 at 115200).
    astia::hw::uart16550 console{com1_base, 0, astia::hw::uart_access::port_byte};

    [[noreturn]] void halt() {
        while (true) {
            asm volatile("cli; hlt");
        }
    }

    void write_u64(u64 value) {
        if (value > 0xFFFFFFFFull)
            console.write_hex(value, 16);
        else
            console.write_hex(value, 8);
    }

    u16 read_cs() {
        u16 value = 0;

        asm volatile("movw %%cs, %0" : "=r"(value));

        return value;
    }

    /// Highest end address of usable RAM, from the Multiboot memory map when
    /// the loader provided one, otherwise from the classic lower/upper KiB
    /// fields.  Falls back to 1 MiB when the loader reported nothing.
    u64 usable_top(const multiboot_info& info) {
        u64 top = 0;

        if ((info.flags & multiboot_flag_mmap) != 0 && info.mmap_length != 0) {
            const auto* bytes = reinterpret_cast<const u8*>(info.mmap_addr);
            u32         offset = 0;

            while (offset + sizeof(multiboot_mmap_entry) <= info.mmap_length) {
                const auto* entry =
                    reinterpret_cast<const multiboot_mmap_entry*>(bytes + offset);

                // Multiboot1 type 1 is available RAM.
                if (entry->type == 1) {
                    const u64 end = entry->base + entry->length;

                    if (end > top)
                        top = end;
                }

                // `size` counts the entry after the size field itself.
                offset += entry->size + sizeof(entry->size);
            }
        }

        if (top == 0 && (info.flags & multiboot_flag_memory) != 0) {
            top = kernel_load_base + (static_cast<u64>(info.mem_upper) << 10);
        }

        if (top < kernel_load_base + page_size_4m)
            top = kernel_load_base + page_size_4m;

        return top;
    }
} // namespace

extern "C" void astia_i686_early_main(u32 multiboot_magic, u32 multiboot_info_address) {
    console.initialize(com1_clock);

    console.write_line("ASTIA I686 PC BOOT: EARLY STAGE");
    console.write("multiboot: magic=0x");
    console.write_hex(multiboot_magic, 8);
    console.write(" info=0x");
    console.write_hex(multiboot_info_address, 8);
    console.write_line("");

    if (multiboot_magic != multiboot_boot_magic) {
        console.write_line("multiboot: error bad boot magic");
        halt();
    }

    const auto& info = *reinterpret_cast<const multiboot_info*>(multiboot_info_address);

    console.write("memory: lower=0x");
    console.write_hex(info.mem_lower, 8);
    console.write(" upper=0x");
    console.write_hex(info.mem_upper, 8);
    console.write(" top=0x");
    write_u64(usable_top(info));
    console.write_line("");

    if ((info.flags & multiboot_flag_cmdline) != 0 && info.cmdline != 0) {
        const auto* cmdline = reinterpret_cast<const char*>(info.cmdline);
        char        buffer[cmdline_print_limit + 1];
        u32         length = 0;

        for (u32 index = 0; index < cmdline_print_limit && cmdline[index] != '\0'; ++index) {
            buffer[length++] = cmdline[index];
        }

        buffer[length] = '\0';

        console.write("cmdline: ");
        console.write(buffer);
        console.write_line("");
    }

    astia::arch::i686::gdt::install();

    console.write("gdt: base=0x");
    console.write_hex(astia::arch::i686::gdt::base(), 8);
    console.write(" limit=0x");
    console.write_hex(astia::arch::i686::gdt::limit(), 4);
    console.write(" cs=0x");
    console.write_hex(read_cs(), 4);
    console.write_line("");
    console.write_line("ASTIA I686 PC BOOT: GDT READY");

    if (!astia::arch::i686::interrupts::install()) {
        console.write_line("idt: error");
        halt();
    }

    console.write("idt: base=0x");
    console.write_hex(astia::arch::i686::interrupts::idt_base(), 8);
    console.write(" limit=0x");
    console.write_hex(astia::arch::i686::interrupts::idt_limit(), 4);
    console.write_line("");
    console.write_line("ASTIA I686 PC BOOT: IDT READY");

    if (!astia::arch::i686::paging::enable_identity(usable_top(info))) {
        console.write_line("paging: error");
        halt();
    }

    console.write("paging: cr0=0x");
    console.write_hex(astia::arch::i686::paging::read_cr0(), 8);
    console.write(" cr3=0x");
    console.write_hex(astia::arch::i686::paging::read_cr3(), 8);
    console.write(" mapped=0x");
    write_u64(astia::arch::i686::paging::mapped_bytes());
    console.write_line("");
    console.write_line("ASTIA I686 PC BOOT: PAGING ON");

    astia::arch::i686::pic::remap();
    astia::arch::i686::pit::start(astia::boot::i686::pc::irq::timer_hz);
    astia::arch::i686::pic::unmask(0);

    console.write("pit: hz=0x");
    console.write_hex(astia::boot::i686::pc::irq::timer_hz, 8);
    console.write(" divisor=0x");
    console.write_hex(astia::arch::i686::pit::input_hz /
                         astia::boot::i686::pc::irq::timer_hz, 4);
    console.write_line("");
    console.write_line("ASTIA I686 PC BOOT: TIMER ARMED");

    asm volatile("sti" ::: "memory");

    while (astia::boot::i686::pc::irq::timer_ticks < timer_proof_ticks) {
        asm volatile("hlt");
    }

    asm volatile("cli" ::: "memory");

    astia::arch::i686::pic::mask(0);

    console.write("timer: delivered=0x");
    console.write_hex(astia::boot::i686::pc::irq::timer_ticks, 8);
    console.write_line("");
    console.write_line("ASTIA I686 PC BOOT: TIMER TICK OK");

    // Software-interrupt proof: the IDT gate for 0x42 must dispatch and iret
    // must return to the next instruction.
    console.write_line("ASTIA I686 PC BOOT: INT PROBE");
    asm volatile("int $0x42" ::: "memory");
    console.write_line("ASTIA I686 PC BOOT: INT RETURNED");

    console.write_line("ASTIA I686 PC BOOT: HALT");
    halt();
}
