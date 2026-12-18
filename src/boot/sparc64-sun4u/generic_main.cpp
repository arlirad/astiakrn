#include <astia/arch/cpu.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/platform.hpp>
#include <astia/common.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "board.hpp"
#include "mmu.hpp"
#include "serial.hpp"
#include "tsb_defs.h"

extern "C" void kmain_entry(void* start_info);
namespace astia::boot::sparc64::sun4u {
    void register_serial_console();
}
extern "C" void       astia_sparc64_initialize_page_map();
extern "C" void       astia_sparc64_adopt_windows();
extern "C" void       astia_sparc64_seed_windows(astia::u64* out);
extern "C" void       astia_sparc64_reset_window_state();
extern "C" void       astia_sparc64_activate_tsb(astia::u64 d, astia::u64 i);
extern "C" char       astia_sparc64_trap_table[];
extern "C" char       astia_sparc64_miss_handlers_start[];
extern "C" char       astia_sparc64_trap_code_end[];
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
    // translate its stack pages.
    astia_sparc64_adopt_windows();

    // Fill the TSB while the firmware still owns the MMU registers.
    if (!mmu::prepare_tsb(kernel_virtual_base, reinterpret_cast<astia::u64>(__image_end),
                          kernel_load_delta))
        fail("TSB initialization failed");

    // Lock the trap path in the TLB while the firmware MMU still translates:
    // a fault path must never depend on a TSB lookup of its own code.  The
    // activation routine is included because it runs with the gate closed
    // between the TSB register writes and the ready flag.
    {
        const mmu::address_range kernel_image = {
            kernel_virtual_base, reinterpret_cast<astia::u64>(__image_end)};
        const mmu::address_range locked[] = {
            {reinterpret_cast<astia::u64>(astia_sparc64_trap_table),
             reinterpret_cast<astia::u64>(astia_sparc64_trap_table) + 0x8000},
            {reinterpret_cast<astia::u64>(astia_sparc64_miss_handlers_start),
             reinterpret_cast<astia::u64>(astia_sparc64_trap_code_end)},
            {reinterpret_cast<astia::u64>(trap_stack_bottom),
             reinterpret_cast<astia::u64>(trap_stack_top)},
            {reinterpret_cast<astia::u64>(trap_frame_storage),
             reinterpret_cast<astia::u64>(trap_frame_storage) + 0x1000},
            {reinterpret_cast<astia::u64>(&astia_sparc64_trap_dispatch),
             reinterpret_cast<astia::u64>(&astia_sparc64_trap_dispatch) + 8},
            {reinterpret_cast<astia::u64>(&astia_sparc64_activate_tsb),
             reinterpret_cast<astia::u64>(&astia_sparc64_activate_tsb) + 8},
        };

        for (const auto& range : locked) {
            if (!mmu::lock_region(range.start, range.end, kernel_load_delta,
                                  kernel_image))
                fail("TLB locking failed");
        }
    }

    install_trap_table();

    const astia::u64 tsb_register = mmu::tsb_register_value();

    astia_sparc64_activate_tsb(tsb_register, tsb_register);
    astia_sparc64_reset_window_state();

    // Seed every window with a valid %o6 before any C call chain can spill a
    // window that was never saved: a zero %o6 faults unaligned on spill.
    {
        astia::u64 seed_o6[8]{};

        astia_sparc64_seed_windows(seed_o6);

        serial::write("window seed:");

        for (astia::u32 index = 0; index < 8; ++index) {
            serial::write(" ");
            serial::write_hex(seed_o6[index], 16);
        }

        serial::write_line("");
    }

    serial::write_line("ASTIA SPARC64 SUN4U GENERIC: mmu ready");

    astia_sparc64_initialize_page_map();

    // The generic kernel reaches physical memory through the direct map:
    // install the RAM window in the TSB and point the frame allocator at it.
    for (astia::u64 physical = 0; physical < ram_window; physical += mmu::page_size_8k) {
        if (!mmu::tsb_add_mapping(astia::arch::kernel_base + physical, physical,
                                  mmu::page_kind::normal, kernel_load_delta))
            fail("direct map failed");
    }

    astia::mm::kernel_frames().configure_access(
        [](astia::u64 physical) -> void* {
            return reinterpret_cast<void*>(astia::arch::kernel_base + physical);
        },
        [](const void* address) -> astia::u64 {
            return reinterpret_cast<astia::u64>(address) - astia::arch::kernel_base;
        });

    {
        const astia::u64 va = mmu::tsb_address() + ((0x100100000ull >> 13) & 0xffff) * 16;
        astia::u64       tag = 0;
        astia::u64       tte = 0;

        __asm__ volatile("ldxa [%1] 0x15, %0" : "=r"(tag) : "r"(va - kernel_load_delta));
        __asm__ volatile("ldxa [%1] 0x15, %0"
                         : "=r"(tte)
                         : "r"(va - kernel_load_delta + 8));

        astia::u64 tag1 = 0;
        astia::u64 tte1 = 0;

        __asm__ volatile("ldxa [%1] 0x15, %0"
                         : "=r"(tag1)
                         : "r"(va + TSB_WAY_BYTES - kernel_load_delta));
        __asm__ volatile("ldxa [%1] 0x15, %0"
                         : "=r"(tte1)
                         : "r"(va + TSB_WAY_BYTES - kernel_load_delta + 8));

        serial::write("dbg slot=");
        serial::write_hex(va, 16);
        serial::write(" tag0=");
        serial::write_hex(tag, 16);
        serial::write(" tag1=");
        serial::write_hex(tag1, 16);
        serial::write(" tte0=");
        serial::write_hex(tte, 16);
        serial::write(" tte1=");
        serial::write_hex(tte1, 16);
        serial::write_line("");
    }

    serial::write_line("ASTIA SPARC64 SUN4U GENERIC: page map ready");

    astia::boot::sparc64::sun4u::register_serial_console();

    kmain_entry(nullptr);

    fail("kmain returned");
}
