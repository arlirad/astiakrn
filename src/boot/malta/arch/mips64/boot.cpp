#include <astia/arch/context.hpp>
#include <astia/arch/mips/cp0.hpp>
#include <astia/boot.hpp>
#include <astia/common.hpp>
#include <astia/log.hpp>

#include "board.hpp"
#include "dev/console.hpp"

extern "C" void       kmain_entry(void* start_info);
extern "C" astia::u32 astia_mips64_fpu_present;

namespace {
    using namespace astia;

    constexpr u32 max_prom_entries = 16;

    u64 physical_of(const void* address) {
        return reinterpret_cast<u64>(address) - plat::malta::ram_base;
    }

    bool starts_with(const char* text, const char* prefix) {
        while (*prefix != '\0') {
            if (*text++ != *prefix++)
                return false;
        }

        return true;
    }

    /// Pointer just past `needle` in `text`, or nullptr.
    const char* find(const char* text, const char* needle) {
        usz length = 0;

        while (needle[length] != '\0') {
            ++length;
        }

        for (; *text != '\0'; ++text) {
            if (starts_with(text, needle))
                return text + length;
        }

        return nullptr;
    }

    bool parse_number(const char*& text, bool hexadecimal, u64& value) {
        value = 0;

        u32 digits = 0;

        while (*text != '\0') {
            const char character = *text;
            u32        digit     = 0;

            if (character >= '0' && character <= '9')
                digit = static_cast<u32>(character - '0');
            else if (hexadecimal && character >= 'a' && character <= 'f')
                digit = static_cast<u32>(character - 'a') + 10;
            else if (hexadecimal && character >= 'A' && character <= 'F')
                digit = static_cast<u32>(character - 'A') + 10;
            else
                break;

            value = value * (hexadecimal ? 16u : 10u) + digit;

            ++text;
            ++digits;
        }

        return digits != 0;
    }

    struct initrd_range {
        u64 start = 0;
        u64 size  = 0;
    };

    void scan_initrd(const char* text, initrd_range& range) {
        if (const char* value = find(text, "rd_start=0x")) {
            u64 start = 0;

            if (parse_number(value, true, start)) {
                // QEMU writes the KSEG0 address of the initrd.
                range.start = start >= plat::malta::ram_base
                                  ? start - plat::malta::ram_base
                                  : start;
            }
        }

        if (const char* value = find(text, "rd_size=")) {
            u64 size = 0;

            if (parse_number(value, false, size))
                range.size = size;
        }
    }

    [[noreturn]] void halt() {
        while (true) {
            __asm__ volatile("wait");
        }
    }

    /// Early diagnostic console over the Malta FPGA UART, registered before
    /// the generic device init so boot logs reach the serial line even when an
    /// init step fails.
    class malta_console final : public dev::console_backend {
        public:
        bool write_byte(u8 byte) override {
            auto* uart = reinterpret_cast<volatile u32*>(plat::malta::uart_base);

            // Registers are 8 bytes apart: index 5 (LSR) is u32 slot 10.
            constexpr u32 line_status_slot = 5 * 2;
            constexpr u32 transmit_empty   = 1u << 5;
            constexpr u32 spin_limit       = 1u << 20;

            u32 spins = 0;

            while ((uart[line_status_slot] & transmit_empty) == 0 && spins < spin_limit) {
                ++spins;
            }

            if (spins == spin_limit)
                return false;

            uart[0] = byte;

            return true;
        }
    };

    malta_console early_console;

    void uart_line(const char* text) {
        while (*text != '\0') {
            (void) early_console.write_byte(static_cast<u8>(*text++));
        }

        (void) early_console.write_byte('\n');
    }

    void uart_hex(u64 value, u32 digits) {
        auto* uart = reinterpret_cast<volatile u32*>(plat::malta::uart_base);

        for (u32 index = 0; index < digits; ++index) {
            const u32 shift = (digits - 1 - index) * 4;
            const u32 digit = static_cast<u32>((value >> shift) & 0xfu);

            uart[0] = digit < 10 ? '0' + digit : 'a' + (digit - 10);
        }
    }

    extern "C" const char __text_start[];
    extern "C" const char __text_end[];
    extern "C" u64        astia_mips64_kernel_stack_top;

    /// Weak hook from the task frame guard: dump the frame words and halt.
    void frame_guard_report(const void* frame) {
        auto* uart = reinterpret_cast<volatile u32*>(plat::malta::uart_base);

        for (const char* text = "frame guard: "; *text != '\0'; ++text) {
            uart[0] = static_cast<u32>(*text);
        }

        uart_hex(reinterpret_cast<u64>(frame), 16);

        const auto* words = static_cast<const u64*>(frame);

        for (u32 index = 0; index < 16; ++index) {
            uart[0] = ' ';

            uart_hex(words[index], 16);
        }

        uart[0] = '\n';

        // The guard runs inside the resume/suspend that is checking the frame,
        // so the stack still holds the call chain that led here: print every
        // word inside the kernel text window as a minimal backtrace.
        u64 stack_pointer  = 0;
        u64 return_address = 0;

        __asm__ volatile("move %0, $sp" : "=r"(stack_pointer));
        __asm__ volatile("move %0, $ra" : "=r"(return_address));

        for (const char* text = "frame guard ra="; *text != '\0'; ++text) {
            uart[0] = static_cast<u32>(*text);
        }

        uart_hex(return_address, 16);

        uart[0] = '\n';

        const u64 text_begin = reinterpret_cast<u64>(__text_start);
        const u64 text_end   = reinterpret_cast<u64>(__text_end);

        const auto* stack = reinterpret_cast<const u64*>(stack_pointer);

        // Bound the scan to the current kernel stack when it is known: the
        // stack grows down from its top, so anything above is other memory.
        const u64 stack_top = astia_mips64_kernel_stack_top;

        u32 printed = 0;

        for (usz index = 0; index < 2048 && printed < 24; ++index) {
            if (stack_top > stack_pointer &&
                stack_pointer + index * sizeof(u64) >= stack_top)
                break;

            const u64 value = stack[index];

            if (value < text_begin || value >= text_end)
                continue;

            for (const char* text = "frame guard bt="; *text != '\0'; ++text) {
                uart[0] = static_cast<u32>(*text);
            }

            uart_hex(value, 16);

            uart[0] = '\n';

            ++printed;
        }

        while (true) {
            __asm__ volatile("wait");
        }
    }
} // namespace

// The Malta bootloader enters with a0 argc, a1 prom pointer table, a2 a1+8 and
// a3 usable RAM bytes.  The prom table is a NULL-terminated char*[] whose
// strings carry the command line and, with -initrd, rd_start/rd_size.
extern "C" [[noreturn]] void astia_mips64_early_main(astia::u64 argc, astia::u64 argv,
                                                     astia::u64 envp,
                                                     astia::u64 memsize) {
    using namespace astia;

    (void) argc;
    (void) envp;

    // Boot logs must be visible even if a later init step fails.
    (void) dev::register_console("/dev/console", &early_console);

    // CP1 is optional: the switch must not touch FP registers without it.
    {
        const u32 config1 = arch::mips::cp0::read_config1();

        astia_mips64_fpu_present = (config1 & 1u) != 0 ? 1u : 0u;

        if (astia_mips64_fpu_present == 0)
            uart_line("cp0: no CP1 unit; FP context switching disabled");
    }

    // EntryLo.XI (non-executable mappings) is honoured only when
    // PageGrain.XIE is set.  Enable it only when the CPU advertises the
    // Release 3 protection bits, and verify the write stuck instead of
    // assuming: on a CPU without RXI the kernel degrades to W^X-less pages
    // and to_entry_lo says so once.
    {
        const u32 config3 = arch::mips::cp0::read_config3();

        if ((config3 & arch::mips::cp0::config3_rxi) != 0) {
            arch::mips::cp0::write_page_grain(arch::mips::cp0::read_page_grain() |
                                              arch::mips::cp0::page_grain_xie);

            if ((arch::mips::cp0::read_page_grain() & arch::mips::cp0::page_grain_xie) ==
                0)
                uart_line("cp0: PageGrain.XIE did not stick; port is W^X-less");
        }
        else {
            uart_line("cp0: no RXI; EntryLo.XI unavailable, port is W^X-less");
        }
    }

    boot::boot_info info{};

    (void) info.memory.try_add(0, memsize, mm::memory_type::usable);

    extern char __kernel_start[];
    extern char __kernel_end[];

    const u64 kernel_physical = physical_of(__kernel_start);
    const u64 kernel_size     = static_cast<u64>(__kernel_end - __kernel_start);

    info.memory.add(kernel_physical, kernel_size, mm::memory_type::reserved);

    // The frame allocator only subtracts ranges from boot_reservations, not
    // same-map reserved entries: publish the image there or its metadata can
    // overwrite the kernel.
    info.boot_data.paddr = kernel_physical;
    info.boot_data.size  = kernel_size;

    // The prom table is an array of 32-bit char* values (QEMU writes
    // uint32_t slots), not 64-bit pointers.  Sign-extend each KSEG0 address
    // into the 64-bit register form - reading it as u64 would pair two slots
    // into one bogus address.
    const auto* table = reinterpret_cast<const u32*>(argv);

    initrd_range initrd{};
    const char*  command_line = nullptr;

    for (u32 index = 0; index < max_prom_entries; ++index) {
        const u32 slot = table[index];
        if (slot == 0)
            break;

        const auto* text = reinterpret_cast<const char*>(
            static_cast<u64>(static_cast<i64>(static_cast<i32>(slot))));

        if (index == 1)
            command_line = text;

        scan_initrd(text, initrd);
    }

    info.cmdline = command_line;

    if (initrd.size != 0) {
        info.initrd.paddr = initrd.start;
        info.initrd.size  = initrd.size;
    }

    kmain_entry(&info);

    halt();
}

extern "C" void astia_frame_guard_failed(const void* frame) {
    frame_guard_report(frame);
}
