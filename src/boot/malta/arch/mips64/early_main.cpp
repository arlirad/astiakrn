#include <astia/arch/mips/cp0.hpp>
#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

#include "asid.hpp"
#include "board.hpp"
#include "context.hpp"
#include "cpu.hpp"
#include "irq.hpp"
#include "page_table.hpp"
#include "timer.hpp"
#include "tlb.hpp"

extern "C" char __vector_table[];

namespace {
    using namespace astia;

    /// Interrupts proven before the stage reports success and halts.
    constexpr u32 proof_ticks = 5;

    [[noreturn]] void halt() {
        while (true) {
            arch::mips64::cpu::wait();
        }
    }

    // Cooperative context-switch proof: switch into a prepared kernel context
    // which records its argument and switches straight back.
    arch::context main_context;
    arch::context test_context;
    alignas(16) u8 test_stack[8192];
    volatile u32 context_marker = 0;

    void context_test_entry(u64 argument) {
        context_marker = static_cast<u32>(argument);

        arch::context_switch(&test_context, &main_context);
    }

    // Static arena for the software page-table proof: four 4 KiB tables.
    alignas(4096) u8 page_arena[4 * 4096];

    u64 arena_allocate(void* context, u32 pages) {
        constexpr u32 arena_pages = sizeof page_arena / 4096;

        auto& next = *static_cast<u32*>(context);

        if (pages == 0 || next + pages > arena_pages)
            return 0;

        auto* page = page_arena + static_cast<usz>(next) * 4096;

        for (usz index = 0; index < static_cast<usz>(pages) * 4096; ++index) {
            page[index] = 0;
        }

        next += pages;

        return reinterpret_cast<u64>(page) - arch::mips::kseg0_base;
    }
} // namespace

// QEMU's Malta bootloader enters with the YAMON convention: a0 argc,
// a1 argv, a2 envp, a3 memory size.
extern "C" void astia_mips64_early_main(astia::u64 argc, astia::u64 argv, astia::u64 envp,
                                        astia::u64 memsize) {
    using namespace astia;

    hw::uart16550 console{plat::malta::uart_base, plat::malta::uart_register_shift,
                          plat::malta::uart_access};

    console.initialize(plat::malta::uart_clock);

    console.write_line("ASTIA MIPS64 MALTA BOOT: EARLY STAGE");
    console.write("entry: a0=0x");
    console.write_hex(argc, 8);
    console.write(" a1=0x");
    console.write_hex(argv, 16);
    console.write(" a2=0x");
    console.write_hex(envp, 16);
    console.write(" a3=0x");
    console.write_hex(memsize, 8);
    console.write_line("");

    const u32 status = arch::mips64::cpu::status();
    const u32 ebase  = arch::mips64::cpu::ebase();

    console.write("cp0: status=0x");
    console.write_hex(status, 8);
    console.write(" ebase=0x");
    console.write_hex(ebase, 8);
    console.write(" vectors=0x");
    console.write_hex(reinterpret_cast<u64>(__vector_table), 16);
    console.write_line("");

    // EntryLo.XI is honoured only when PageGrain.XIE is set; the bit is
    // ignored on implementations without the Release 3 protection bits.
    astia::arch::mips::cp0::write_page_grain(astia::arch::mips::cp0::read_page_grain() |
                                             astia::arch::mips::cp0::page_grain_xie);

    if ((status & ((1u << 2) | (1u << 22))) != 0) {
        console.write_line("cp0: error ERL/BEV still set");
        halt();
    }

    if (ebase != (reinterpret_cast<u64>(__vector_table) & 0xffffffffu)) {
        console.write_line("cp0: error ebase does not match the vector table");
        halt();
    }

    console.write_line("ASTIA MIPS64 MALTA BOOT: EXCEPTION VECTORS");

    // TLB proof: map one user virtual page onto a spare RAM page and access
    // it through the TLB.  KSEG0 keeps the kernel itself out of the TLB.
    {
        constexpr u64 test_virtual  = 0x10000000;
        constexpr u64 test_physical = 0x01000000;
        constexpr u32 test_pattern  = 0x5a5aa5a5;

        arch::mips64::tlb::purge_all();

        arch::mips64::tlb::entry mapping;

        mapping.virtual_page  = test_virtual;
        mapping.even_physical = test_physical;
        mapping.even_valid    = true;

        arch::mips64::tlb::install(0, mapping);

        u32        probe_index = 0;
        const bool found       = arch::mips64::tlb::probe(test_virtual, 0, probe_index);

        auto* page = reinterpret_cast<volatile u32*>(test_virtual);

        *page = test_pattern;

        const u32 readback = *page;

        const arch::mips64::tlb::entry installed = arch::mips64::tlb::read(0);

        console.write("tlb: entries=0x");
        console.write_hex(arch::mips64::tlb::entry_count(), 8);
        console.write(" index=0x");
        console.write_hex(probe_index, 8);
        console.write(" va=0x");
        console.write_hex(test_virtual, 8);
        console.write(" pa=0x");
        console.write_hex(installed.even_physical, 8);
        console.write(" data=0x");
        console.write_hex(readback, 8);
        console.write_line("");

        if (!found || readback != test_pattern ||
            installed.even_physical != test_physical) {
            console.write_line("tlb: error");
            halt();
        }

        console.write_line("ASTIA MIPS64 MALTA BOOT: TLB MAP OK");
    }

    {
        constexpr u64 marker = 0xc0de1234;

        arch::context_prepare_kernel_entry(
            &test_context, reinterpret_cast<u64>(test_stack + sizeof test_stack),
            reinterpret_cast<u64>(&context_test_entry), marker);

        arch::context_switch(&main_context, &test_context);

        console.write("context: marker=0x");
        console.write_hex(context_marker, 8);
        console.write_line("");

        if (context_marker != marker) {
            console.write_line("context: error");
            halt();
        }

        console.write_line("ASTIA MIPS64 MALTA BOOT: CONTEXT SWITCH OK");
    }

    {
        using namespace astia::arch::mips;

        constexpr u64 test_virtual   = 0x20000000;
        constexpr u64 test_physical  = 0x02000000;
        constexpr u64 test_flags     = pte_present | pte_writable | pte_user;
        constexpr u64 expected_flags = test_flags;

        u32 next = 0;

        page_allocator allocator{&next, arena_allocate, nullptr};

        page_table table;

        const bool created = table.create(allocator);
        const bool mapped =
            created && table.map_4k(test_virtual, test_physical, test_flags);

        u64        translated = 0;
        u64        flags      = 0;
        const bool found      = table.translate(test_virtual, translated, flags);

        const bool unmapped = table.unmap(test_virtual);

        u64        after       = 0;
        u64        after_flags = 0;
        const bool gone        = !table.translate(test_virtual, after, after_flags);

        asid_allocator asids;

        const u32 asid_a = asids.allocate(&table);
        const u32 asid_b = asids.allocate(&table);

        asids.release(asid_a);

        const u32 asid_c = asids.allocate(&table);

        console.write("swpage: root=0x");
        console.write_hex(table.root(), 8);
        console.write(" va=0x");
        console.write_hex(test_virtual, 8);
        console.write(" pa=0x");
        console.write_hex(translated, 8);
        console.write(" flags=0x");
        console.write_hex(flags, 2);
        console.write(" unmap=0x");
        console.write_hex(after, 8);
        console.write(" asid=0x");
        console.write_hex(asid_c, 2);
        console.write_line("");

        if (!created || !mapped || !found || translated != test_physical ||
            flags != expected_flags || !unmapped || !gone || asid_a == 0 || asid_b == 0 ||
            asid_a == asid_b || asid_c != asid_a) {
            console.write_line("swpage: error");
            halt();
        }

        console.write_line("ASTIA MIPS64 MALTA BOOT: SOFTWARE PAGE TABLE OK");
    }

    {
        using namespace astia::arch;

        mips::tlb_pair_allocator pairs;

        if (!pairs.initialize(mips64::tlb::backend(), 0)) {
            console.write_line("pair: error initialize");
            halt();
        }

        pairs.purge_all();

        constexpr u64 pair_base   = 0x30000000;
        constexpr u64 pair_even   = 0x03000000;
        constexpr u64 pair_odd    = 0x03001000;
        constexpr u32 pair_marker = 0x11223344;

        const bool mapped_even = pairs.map_4k(pair_base, pair_even, 0);
        const bool mapped_odd  = pairs.map_4k(pair_base + 0x1000, pair_odd, 0);

        u32        index_even  = 0;
        u32        index_odd   = 0;
        const bool probed_even = mips64::tlb::probe(pair_base, 0, index_even);
        const bool probed_odd  = mips64::tlb::probe(pair_base + 0x1000, 0, index_odd);

        auto* even_page = reinterpret_cast<volatile u32*>(pair_base);
        auto* odd_page  = reinterpret_cast<volatile u32*>(pair_base + 0x1000);

        *even_page = pair_marker;
        *odd_page  = pair_marker ^ 0xffffffffu;

        const u32 even_data = *even_page;
        const u32 odd_data  = *odd_page;

        const bool unmapped_even = pairs.unmap_4k(pair_base, 0);
        const bool unmapped_odd  = pairs.unmap_4k(pair_base + 0x1000, 0);

        u32        after = 0;
        const bool gone  = !mips64::tlb::probe(pair_base, 0, after);

        console.write("pair: index=0x");
        console.write_hex(index_even, 8);
        console.write(" even=0x");
        console.write_hex(pair_even, 8);
        console.write(" odd=0x");
        console.write_hex(pair_odd, 8);
        console.write(" data=0x");
        console.write_hex(even_data, 8);
        console.write(",0x");
        console.write_hex(odd_data, 8);
        console.write(" freed=0x");
        console.write_hex(gone ? 1 : 0, 8);
        console.write_line("");

        if (!mapped_even || !mapped_odd || !probed_even || !probed_odd ||
            index_even != index_odd || even_data != pair_marker ||
            odd_data != (pair_marker ^ 0xffffffffu) || !unmapped_even || !unmapped_odd ||
            !gone) {
            console.write_line("pair: error");
            halt();
        }

        console.write_line("ASTIA MIPS64 MALTA BOOT: TLB PAIR OK");
    }

    {
        console.write_line("ASTIA MIPS64 MALTA BOOT: SYSCALL PROBE");

        register u64 number __asm__("v0")   = 0x42;
        register u64 argument __asm__("a0") = 0x1234;

        __asm__ volatile("syscall" : "+r"(number) : "r"(argument) : "memory");

        console.write("syscall: returned v0=0x");
        console.write_hex(number, 8);
        console.write_line("");
        console.write_line("ASTIA MIPS64 MALTA BOOT: SYSCALL RETURNED");
    }

    arch::mips64::timer::rearm(boot::malta::irq::timer_interval);

    console.write("timer: interval=0x");
    console.write_hex(boot::malta::irq::timer_interval, 8);
    console.write(" count=0x");
    console.write_hex(arch::mips64::timer::count(), 8);
    console.write_line("");

    arch::mips64::timer::enable_interrupt();
    console.write_line("ASTIA MIPS64 MALTA BOOT: TIMER ARMED");
    arch::mips64::timer::enable();

    while (boot::malta::irq::timer_ticks < proof_ticks) {
        arch::mips64::cpu::wait();
    }

    arch::mips64::timer::disable();

    console.write("timer: delivered=0x");
    console.write_hex(boot::malta::irq::timer_ticks, 8);
    console.write(" count=0x");
    console.write_hex(arch::mips64::timer::count(), 8);
    console.write_line("");
    console.write_line("ASTIA MIPS64 MALTA BOOT: TIMER TICK OK");

    halt();
}
