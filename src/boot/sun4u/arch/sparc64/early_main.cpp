#include <astia/common.hpp>

#include "board.hpp"
#include "mmu.hpp"
#include "serial.hpp"
#include "timer.hpp"
#include "trap_state.hpp"

extern "C" astia::u64 handoff_regs[8];
extern "C" char       astia_sparc64_trap_table[];
extern "C" char       astia_sparc64_miss_handlers_start[];
extern "C" char       astia_sparc64_trap_code_end[];
extern "C" char       astia_sparc64_miss_handlers_end[];
extern "C" void       astia_sparc64_adopt_windows();
extern "C" astia::u64 astia_sparc64_window_return_probe(astia::u64* image,
                                                        astia::u64  canary);
extern "C" void       astia_sparc64_reset_window_state();
extern "C" void       astia_sparc64_activate_tsb(astia::u64 d, astia::u64 i);
extern "C" char       early_stack_bottom[];
extern "C" char       early_stack_top[];
extern "C" char       trap_stack_bottom[];
extern "C" char       trap_stack_top[];
extern "C" char       trap_frame_storage[];
extern "C" void       astia_sparc64_trap_dispatch();
extern "C" char       __image_end[];
extern "C" char       __text_end[];
extern "C" char       __rodata_start[];
extern "C" char       __kernel_symbol_table_start[];
extern "C" char       __data_start[];
extern "C" char       __bss_start[];

namespace {
    using namespace astia::plat::sparc64_sun4u;
    namespace mmu    = astia::arch::sparc64::mmu;
    namespace serial = astia::arch::sparc64::serial;
    namespace timer  = astia::arch::sparc64::timer;

    // 10 ms at the 100 MHz %tick clock, five interrupts for the proof.
    constexpr astia::u64 timer_interval_ticks = 1000000;
    constexpr astia::u64 timer_proof_ticks    = 5;

    // OpenBIOS loads the image 0x3FC04000 below its linked addresses.
    constexpr astia::u64 kernel_load_delta = kernel_virtual_base - 0x400000;

    // A virtual window used only to prove that the MMU translates: the port
    // inserts its own locked TLB entry for it, pointed at the page holding
    // mmu_proof_target, and writes through it.
    constexpr astia::u64 proof_virtual_base      = 0x50000000;
    constexpr astia::u64 proof_instruction_base  = 0x50002000;
    constexpr astia::u64 proof_value             = 0x0123456789abcdefull;
    constexpr astia::u64 instruction_proof_value = 0xfeedface;

    struct firmware_client_call {
        // IEEE 1275 cells are 64 bits on this SPARC64 client interface.
        astia::u64 service;
        astia::i64 nargs;
        astia::i64 nreturns;
        astia::u64 result;
    };

    alignas(8) const char firmware_milliseconds[] = "milliseconds";

    alignas(mmu::page_size_8k) volatile astia::u64 mmu_proof_target =
        0xa5a5a5a5a5a5a5a5ull;

    [[gnu::noinline]] astia::u64 instruction_proof_target() {
        return instruction_proof_value;
    }

    [[nodiscard]] astia::u64 read_pstate() {
        astia::u64 value = 0;

        __asm__ volatile("rdpr %%pstate, %0" : "=r"(value));

        return value;
    }

    [[nodiscard]] astia::u64 read_cwp() {
        astia::u64 value = 0;

        __asm__ volatile("rdpr %%cwp, %0" : "=r"(value));

        return value;
    }

    [[nodiscard]] astia::u64 read_tl() {
        astia::u64 value = 0;

        __asm__ volatile("rdpr %%tl, %0" : "=r"(value));

        return value;
    }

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
        serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: FAIL");
        serial::write_line(reason);
        timer::halt();
    }

    [[nodiscard]] bool prove_translation() {
        const astia::u64 target = reinterpret_cast<astia::u64>(&mmu_proof_target);

        if (!mmu::tsb_add_mapping(proof_virtual_base, target - kernel_load_delta,
                                  mmu::page_kind::normal, kernel_load_delta))
            return false;

        const astia::u64 page_offset = target & (mmu::page_size_8k - 1);
        auto*            probe =
            reinterpret_cast<volatile astia::u64*>(proof_virtual_base + page_offset);

        *probe = proof_value;

        if (mmu_proof_target != proof_value)
            return false;

        // The instruction miss path needs its own window: map the page of a
        // small function and call it through the virtual alias.
        const astia::u64 function =
            reinterpret_cast<astia::u64>(&instruction_proof_target);
        const astia::u64 function_page   = function & ~(mmu::page_size_8k - 1);
        const astia::u64 function_offset = function & (mmu::page_size_8k - 1);

        if (!mmu::tsb_add_mapping(proof_instruction_base,
                                  function_page - kernel_load_delta,
                                  mmu::page_kind::normal, kernel_load_delta))
            return false;

        using proof_function = astia::u64 (*)();
        auto* call =
            reinterpret_cast<proof_function>(proof_instruction_base + function_offset);

        return call() == instruction_proof_value;
    }

    [[nodiscard]] bool prove_firmware_delegation(astia::u64& milliseconds) {
        using firmware_client = astia::i32 (*)(astia::u64*);
        firmware_client_call call{};

        const astia::u64 entry = handoff_regs[4];

        if (entry == 0 || (entry >> 32) != 0)
            return false;

        call.service  = reinterpret_cast<astia::u64>(firmware_milliseconds);
        call.nargs    = 0;
        call.nreturns = 1;
        call.result   = 0;

        const auto       client = reinterpret_cast<firmware_client>(entry);
        const astia::i32 status = client(reinterpret_cast<astia::u64*>(&call));

        milliseconds = call.result;

        return status == 0;
    }

    // Recursion deeper than the register file wraps the window ring: each
    // level keeps a marker in a local register across the recursive call, so
    // a wrong spill or fill corrupts it.
    constexpr astia::u64 window_marker      = 0x1234;
    constexpr astia::u64 window_proof_depth = 20;

    [[gnu::noinline]] astia::u64 walk_windows(astia::u64 depth) {
        register astia::u64 marker asm("l3") = window_marker + depth;

        if (depth == 0)
            return marker;

        const astia::u64 inner = walk_windows(depth - 1);

        if (marker != window_marker + depth)
            return ~astia::u64{0};

        return inner;
    }
} // namespace

extern "C" void astia_sparc64_early_main() {
    serial::initialize();

    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: EARLY STAGE");

    for (astia::u32 index = 0; index < 8; ++index) {
        serial::write("handoff: o");
        serial::write(static_cast<char>('0' + index));
        serial::write('=');
        serial::write_hex(handoff_regs[index], 16);
        serial::write_line("");
    }

    serial::write("handoff: pstate=");
    serial::write_hex(read_pstate(), 4);
    serial::write(" cwp=");
    serial::write_hex(read_cwp(), 2);
    serial::write(" tl=");
    serial::write_hex(read_tl(), 2);
    serial::write(" tba=");
    serial::write_hex(read_tba(), 16);
    serial::write_line("");

    serial::write("console: lsr=");
    serial::write_hex(serial::line_status(), 2);
    serial::write_line("");

    // Keep the level-14 %tick interrupt masked while firmware handlers may
    // still run; the timer proof unmasks it only while waiting.
    timer::set_pil(14);

    firmware_tba = read_tba();

    // Spill the firmware's windows while its own handlers are still active:
    // during adoption every window is written to its own stack, and only the
    // firmware can translate its stack pages.
    astia_sparc64_adopt_windows();

    // Fill the TSB while the firmware still owns the MMU registers.
    if (!mmu::prepare_tsb(kernel_virtual_base, reinterpret_cast<astia::u64>(__image_end),
                          kernel_load_delta))
        fail("TSB initialization failed");

    serial::write("traps: tba=");
    serial::write_hex(read_tba(), 16);
    serial::write_line("");
    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: TRAP TABLE");

    /*
     * Install Astia's table while the firmware mappings are still untouched.
     * The client call is the end-to-end delegation proof. OpenBIOS restores
     * the firmware TBA when its wrapper returns, so reinstall Astia's table
     * immediately afterward.
     */
    install_trap_table();

    astia::u64 firmware_milliseconds_result = 0;

    if (!prove_firmware_delegation(firmware_milliseconds_result))
        fail("firmware delegation proof failed");

    install_trap_table();

    serial::write("firmware: milliseconds=");
    serial::write_hex(firmware_milliseconds_result, 8);
    serial::write_line("");
    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: FIRMWARE DELEGATION OK");

    // Lock the trap path (table, handlers, trap stack, frame and dispatcher)
    // in the TLB while the firmware MMU still translates: a fault path must
    // never depend on a TSB lookup of its own code or data.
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
            {reinterpret_cast<astia::u64>(firmware_milliseconds) &
                 ~(mmu::page_size_8k - 1),
             (reinterpret_cast<astia::u64>(firmware_milliseconds) &
              ~(mmu::page_size_8k - 1)) +
                 mmu::page_size_8k},
        };

        for (const auto& range : locked) {
            if (!mmu::lock_region(range.start, range.end, kernel_load_delta,
                                  kernel_image))
                fail("TLB locking failed");
        }
    }

    // The port owns the MMUs from here on: program the TSB registers and
    // open the miss gate, then leave the firmware's window vectors behind.
    const astia::u64 tsb_register = mmu::tsb_register_value();

    astia_sparc64_activate_tsb(tsb_register, tsb_register);
    astia_sparc64_reset_window_state();

    if (!prove_translation())
        fail("MMU translation proof failed");

    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: MMU OK");

    timer::set_pil(0);
    timer::set_interval(timer_interval_ticks);
    timer::reset_tick_count();
    timer::arm();
    timer::enable_interrupts();

    const astia::u64 deadline =
        timer::read_tick() + timer_interval_ticks * (timer_proof_ticks + 20);

    auto inline_tick = []() {
        astia::u64 value = 0;

        __asm__ volatile("rd %%tick, %0" : "=r"(value));

        return value & 0x7fffffffffffffffull;
    };

    while (timer_ticks < timer_proof_ticks && inline_tick() < deadline) {
    }

    timer::disable_interrupts();

    serial::write("timer: ticks=");
    serial::write_hex(timer_ticks, 16);
    serial::write(" interval=");
    serial::write_hex(timer_interval, 16);
    serial::write(" bad-traps=");
    serial::write_hex(bad_trap_count, 4);
    serial::write_line("");

    if (timer_ticks != timer_proof_ticks || bad_trap_count != 0)
        fail("timer interrupt proof failed");

    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: TIMER TICK OK");

    const astia::u64 window_result = walk_windows(window_proof_depth);

    serial::write("window: result=");
    serial::write_hex(window_result, 16);
    serial::write(" spills=");
    serial::write_hex(window_spill_count, 16);
    serial::write(" fills=");
    serial::write_hex(window_fill_count, 16);
    serial::write_line("");

    if (window_result != window_marker || window_spill_count == 0 ||
        window_fill_count == 0)
        fail("register window proof failed");

    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: WINDOW OK");

    // The async ta return can resume in a window other than the entry one.
    // Prove the unwind-and-restore mechanism in isolation: leak four
    // windows, walk back, restore an image with canaries and check every %o.
    {
        static astia::u64 probe_image[23]{};
        const astia::u64  mismatch =
            astia_sparc64_window_return_probe(probe_image, 0x1234000);

        serial::write("return probe: ");
        serial::write_hex(mismatch, 16);
        serial::write_line("");

        if (mismatch != 0)
            fail("window return proof failed");
    }

    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: WINDOW RETURN OK");
    serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: HALT");

    timer::halt();
}
