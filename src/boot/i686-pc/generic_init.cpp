#include <astia/boot.hpp>
#include <astia/hw/uart16550.hpp>
#include <astia/init.hpp>

#include "board.hpp"
#include "multiboot.hpp"

// Generic-kernel entry for the i686 PC port.  The stage entry (start.S) lands
// in astia_i686_early_main; for the generic graph it only validates the
// Multiboot magic, re-publishes the information pointer as the start_info and
// hands control to the kernel's kmain_entry.  The boot_info init step in this
// file translates the Multiboot1 structure into astia::boot::boot_info.

extern "C" void kmain_entry(void* start_info);

namespace {
    constexpr astia::u32 multiboot_boot_magic = 0x2BADB002;

    [[noreturn]] void halt() {
        while (true) {
            asm volatile("cli; hlt");
        }
    }
} // namespace

namespace astia::boot::i686::pc {
    namespace {
        boot_info parsed_info{};

        core::task<void> step_boot(init::context& ctx) {
            if (ctx.start_info == nullptr ||
                !parse_multiboot1(static_cast<u32>(reinterpret_cast<usz>(ctx.start_info)),
                                  parsed_info))
                co_return error_t::eio;

            ctx.info = &parsed_info;

            co_return error_t::enone;
        }
    } // namespace
} // namespace astia::boot::i686::pc

ASTIA_INIT_STEP(early, boot_info, astia::boot::i686::pc::step_boot)

extern "C" void astia_i686_early_main(astia::u32 multiboot_magic,
                                      astia::u32 multiboot_info_address) {
    if (multiboot_magic != multiboot_boot_magic)
        halt();

    // First diagnostic over COM1, before any init step exists: the generic
    // console (the dev UART driver) is only registered later.
    astia::hw::uart16550 console{astia::plat::i686_pc::com1_base, 0,
                                 astia::hw::uart_access::port_byte};

    console.initialize(astia::plat::i686_pc::com1_clock);
    console.write_line("ASTIA I686 GENERIC: ENTRY");
    console.write("multiboot: magic=0x");
    console.write_hex(multiboot_magic, 8);
    console.write(" info=0x");
    console.write_hex(multiboot_info_address, 8);
    console.write_line("");

    kmain_entry(reinterpret_cast<void*>(static_cast<astia::usz>(multiboot_info_address)));

    halt();
}
