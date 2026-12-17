#include <astia/boot.hpp>
#include <astia/common.hpp>

#include "board.hpp"

extern "C" void kmain_entry(void* start_info);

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

    boot::boot_info info{};

    (void) info.memory.try_add(0, memsize, mm::memory_type::usable);

    extern char __kernel_start[];
    extern char __kernel_end[];

    const u64 kernel_physical = physical_of(__kernel_start);
    const u64 kernel_size     = static_cast<u64>(__kernel_end - __kernel_start);

    info.memory.add(kernel_physical, kernel_size, mm::memory_type::reserved);

    const auto* table = reinterpret_cast<const u64*>(argv);

    initrd_range initrd{};
    const char*  command_line = nullptr;

    for (u32 index = 0; index < max_prom_entries && table[index] != 0; ++index) {
        const auto* text = reinterpret_cast<const char*>(table[index]);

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
