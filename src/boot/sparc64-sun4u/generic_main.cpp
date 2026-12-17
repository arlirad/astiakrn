#include <astia/arch/cpu.hpp>
#include <astia/common.hpp>

#include "board.hpp"
#include "mmu.hpp"
#include "serial.hpp"

extern "C" void       kmain_entry(void* start_info);
extern "C" void       astia_sparc64_initialize_page_map();
extern "C" void       astia_sparc64_adopt_windows();
extern "C" void       astia_sparc64_reset_window_state();
extern "C" char       astia_sparc64_trap_table[];
extern "C" char       astia_sparc64_miss_handlers_start[];
extern "C" char       astia_sparc64_miss_handlers_end[];
extern "C" char       trap_stack_bottom[];
extern "C" char       trap_stack_top[];
extern "C" char       trap_frame_storage[];
extern "C" void       astia_sparc64_trap_dispatch();
extern "C" astia::u64 firmware_tba;
extern "C" char       __image_end[];

namespace {
    using namespace astia::plat::sparc64_sun4u;
    namespace mmu    = astia::arch::sparc64::mmu;
    namespace serial = astia::arch::sparc64::serial;

    constexpr astia::u64 kernel_load_delta = kernel_virtual_base - 0x400000;

    [[nodiscard]] astia::u64 read_tba() {
        astia::u64 value = 0;

        __asm__ volatile("rdpr %%tba, %0" : "=r"(value));

        return value;
    }

    void install_trap_table() {
        __asm__ volatile("wrpr %0, %%tba" : : "r"(astia_sparc64_trap_table) : "memory");
        __asm__ volatile("membar #Sync" : : : "memory");
    }

    [[noreturn]] void fail(const char* reason) {
        serial::write_line("ASTIA SPARC64 SUN4U GENERIC: FAIL");
        serial::write_line(reason);

        while (true) {
            astia::arch::cpu::halt();
        }
    }
} // namespace

// Generic kernel entry for the sun4u port: take over the trap table, adopt
// the register windows, install the TSB, then hand control to the graph.
extern "C" [[noreturn]] void astia_sparc64_early_main() {
    serial::initialize();
    serial::write_line("ASTIA SPARC64 SUN4U GENERIC: enter");

    firmware_tba = read_tba();

    // Flush the firmware's windows while its own handlers can still
    // translate its stack pages, then take over the trap table.
    astia_sparc64_adopt_windows();
    install_trap_table();
    astia_sparc64_reset_window_state();

    // Lock the trap path in the TLB while the firmware MMU still translates:
    // a fault path must never depend on a TSB lookup of its own code.
    {
        const mmu::address_range kernel_image = {
            kernel_virtual_base, reinterpret_cast<astia::u64>(__image_end)};
        const mmu::address_range locked[] = {
            {reinterpret_cast<astia::u64>(astia_sparc64_trap_table),
             reinterpret_cast<astia::u64>(astia_sparc64_trap_table) + 0x8000},
            {reinterpret_cast<astia::u64>(astia_sparc64_miss_handlers_start),
             reinterpret_cast<astia::u64>(astia_sparc64_miss_handlers_end)},
            {reinterpret_cast<astia::u64>(trap_stack_bottom),
             reinterpret_cast<astia::u64>(trap_stack_top)},
            {reinterpret_cast<astia::u64>(trap_frame_storage),
             reinterpret_cast<astia::u64>(trap_frame_storage) + 0x1000},
            {reinterpret_cast<astia::u64>(&astia_sparc64_trap_dispatch),
             reinterpret_cast<astia::u64>(&astia_sparc64_trap_dispatch) + 8},
        };

        for (const auto& range : locked) {
            if (!mmu::lock_region(range.start, range.end, kernel_load_delta,
                                  kernel_image))
                fail("TLB locking failed");
        }
    }

    if (!mmu::initialize_tsb(kernel_virtual_base,
                             reinterpret_cast<astia::u64>(__image_end),
                             kernel_load_delta))
        fail("TSB initialization failed");

    serial::write_line("ASTIA SPARC64 SUN4U GENERIC: mmu ready");

    astia_sparc64_initialize_page_map();

    kmain_entry(nullptr);

    fail("kmain returned");
}
