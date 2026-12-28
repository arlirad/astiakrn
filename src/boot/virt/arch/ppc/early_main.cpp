#include <astia/arch/page_map.hpp>
#include <astia/arch/ppc/entropy.hpp>
#include <astia/boot/ppc/virt.hpp>
#include <astia/common.hpp>
#include <astia/core/endian.hpp>
#include <astia/hw/uart16550.hpp>

#include "arch/ppc/platform.hpp"
#include "board.hpp"
#include "cpu.hpp"
#include "early_boot.hpp"
#include "exception.hpp"
#include "mpic.hpp"
#include "msr.hpp"
#include "timer.hpp"
#include "tlb.hpp"

#if defined(ASTIA_PPC_GENERIC)
#include "console.hpp"
#endif

namespace astia::boot::ppc::fdt {
    virt::error parse(const u8* blob, u32 window_size, virt::boot_info& info);
}

extern "C" void kmain_entry(void* start_info);

namespace {
    using namespace astia::plat::ppc_e500;

    constexpr astia::u32 dtb_window_size = 0x00200000;

    astia::hw::uart16550* console = nullptr;

    volatile astia::u32 fault_dump[8]{};

#if !defined(ASTIA_PPC_GENERIC)
    constexpr astia::u32 proof_ticks = 5;

    astia::u32          timer_reload = 0;
    volatile astia::u32 timer_ticks  = 0;

    /// TLB0/PID isolation proof.  The same effective address is mapped to two
    /// different physical pages under two PIDs; each PID must read back only
    /// its own page.  A PID-blind TLB would always return the first matching
    /// way and the two reads would agree (and be wrong for one of them).
    void tlb0_isolation_check(astia::hw::uart16550& uart) {
        namespace ppc_tlb = astia::arch::ppc::tlb;

        constexpr astia::u64 probe_ea = 0x30000000;
        constexpr astia::u64 page_a   = 0x07000000;
        constexpr astia::u64 page_b   = 0x07100000;
        constexpr astia::u32 pid_a    = 0x11;
        constexpr astia::u32 pid_b    = 0x22;
        constexpr astia::u32 marker_a = 0xaaaaaaaa;
        constexpr astia::u32 marker_b = 0xbbbbbbbb;

        auto* const probe = reinterpret_cast<volatile astia::u32*>(probe_ea);

        const auto install = [] {
            return ppc_tlb::map_page(probe_ea, page_a, pid_a, false, true, true, false) &&
                   ppc_tlb::map_page(probe_ea, page_b, pid_b, false, true, true, false);
        };
        const auto enter = [&](astia::u32 pid) {
            // A PID change invalidates translations (QEMU flushes; hardware
            // tags entries), so reinstall the pair before touching the page.
            ppc_tlb::set_pid(pid);

            return install();
        };

        uart.write_line("ASTIA PPC BOOT: TLB0 PID ISOLATION");

        enter(pid_a);

        *probe = marker_a;

        enter(pid_b);

        *probe = marker_b;

        const bool ok_a = enter(pid_a);

        const astia::u32 read_a = ok_a ? *probe : 0;

        const bool ok_b = enter(pid_b);

        const astia::u32 read_b = ok_b ? *probe : 0;

        ppc_tlb::set_pid(0);
        ppc_tlb::flush_tlb0();

        uart.write("tlb0: pid-a=0x");
        uart.write_hex(read_a, 8);
        uart.write(" pid-b=0x");
        uart.write_hex(read_b, 8);
        uart.write_line("");

        if (!ok_a || !ok_b || read_a != marker_a || read_b != marker_b) {
            uart.write_line("ASTIA PPC BOOT: TLB0 PID ISOLATION FAILED");

            astia::arch::ppc::halt();
        }

        uart.write_line("ASTIA PPC BOOT: TLB0 PID ISOLATION OK");
    }

    /// Kernel-half propagation proof (#530).  The child address space is
    /// created from the kernel map *before* the parent installs a new kernel
    /// window, which is the exact ordering the issue describes. On ppc32 a
    /// kernel mapping is a supervisor TLB1 window with no PID/TID, so both
    /// the child and an unrelated, nonzero-PID address space can read it
    /// through hardware without a parent link.
    void page_map_kernel_half_check(astia::hw::uart16550& uart) {
        using astia::arch::page_flags;
        using astia::arch::page_map;

        // Backing page for the new kernel window.  It lives in the kernel
        // image, which the boot TLB1 window identity-maps, so its physical
        // address is its own address.
        alignas(4096) static astia::u32 backing[1024]{};

        constexpr astia::vaddr_t window = 0x31000000;
        constexpr astia::u32     marker = 0x53005300;

        page_map* parent = astia::arch::kernel_page_map();

        uart.write_line("ASTIA PPC BOOT: PAGE MAP KERNEL-HALF");

        // Both maps exist before the window does: there is nothing to copy.
        page_map child           = page_map::create(parent);
        page_map unrelated_root  = page_map::create(nullptr);
        page_map unrelated_child = page_map::create(&unrelated_root);

        const auto backing_phys = reinterpret_cast<astia::paddr_t>(backing);

        // New kernel-half top-level mapping in the parent only.
        bool ok = parent->map_4k(window, backing_phys,
                                 page_flags::present | page_flags::writable);

        // Run the hardware access as the child, not as the kernel map.
        child.activate();

        auto* const probe = reinterpret_cast<volatile astia::u32*>(window);

        if (ok) {
            *probe = marker;
            ok     = *probe == marker;
        }

        // This address space has a nonzero PID but no kernel-map ancestry.
        // A real load here proves the supervisor TLB1 window is global in
        // hardware; translate() alone would only inspect the software record.
        unrelated_child.activate();
        if (ok)
            ok = *probe == marker;

        const astia::paddr_t parent_sees    = parent->translate(window);
        const astia::paddr_t child_sees     = child.translate(window);
        const astia::paddr_t unrelated_sees = unrelated_child.translate(window);

        astia::arch::kernel_page_map()->activate();

        const bool           unmapped              = parent->unmap(window);
        const astia::paddr_t parent_after_unmap    = parent->translate(window);
        const astia::paddr_t child_after_unmap     = child.translate(window);
        const astia::paddr_t unrelated_after_unmap = unrelated_child.translate(window);

        uart.write("page-map: child=0x");
        uart.write_hex(child.address_space_id(), 2);
        uart.write(" parent-translate=0x");
        uart.write_hex(parent_sees, 8);
        uart.write(" child-translate=0x");
        uart.write_hex(child_sees, 8);
        uart.write(" unrelated-translate=0x");
        uart.write_hex(unrelated_sees, 8);
        uart.write(" after-unmap=0x");
        uart.write_hex(parent_after_unmap, 8);
        uart.write(",0x");
        uart.write_hex(child_after_unmap, 8);
        uart.write(",0x");
        uart.write_hex(unrelated_after_unmap, 8);
        uart.write_line("");

        if (!ok || child.address_space_id() == 0 || parent_sees != backing_phys ||
            child_sees != backing_phys || unrelated_child.address_space_id() == 0 ||
            unrelated_sees != backing_phys || !unmapped ||
            parent_after_unmap != page_map::invalid ||
            child_after_unmap != page_map::invalid ||
            unrelated_after_unmap != page_map::invalid) {
            uart.write_line("ASTIA PPC BOOT: PAGE MAP KERNEL-HALF FAILED");

            astia::arch::ppc::halt();
        }

        uart.write_line("ASTIA PPC BOOT: PAGE MAP KERNEL-HALF OK");
    }

    /// Fault-injection proof for the nesting guard.  The handler below traps,
    /// and IVOR6 is registered to the same handler, so without the guard the
    /// trap would re-enter the handler forever.  The guard must report the
    /// outer fault (the unmapped load that entered the handler) and the inner
    /// one (the trap) and stop.
    void fault_inside_handler(astia::arch::ppc::exception_frame&) {
        asm volatile("trap");
    }

    void nested_exception_check(astia::hw::uart16550& uart) {
        namespace ppc = astia::arch::ppc;

        uart.write_line("ASTIA PPC BOOT: NESTED EXCEPTION GUARD");

        const auto number = [](ppc::exception_number value) {
            return static_cast<astia::u32>(value);
        };

        ppc::set_handler(number(ppc::exception_number::data_storage),
                         fault_inside_handler);
        ppc::set_handler(number(ppc::exception_number::program), fault_inside_handler);
        ppc::set_handler(number(ppc::exception_number::data_tlb), fault_inside_handler);

        // An unmapped kernel load enters IVOR2/IVOR13; the handler then traps
        // into IVOR6, a second guarded exception.
        volatile astia::u32* const unmapped =
            reinterpret_cast<volatile astia::u32*>(0xdead0000u);

        (void) *unmapped;

        uart.write_line("ASTIA PPC BOOT: NESTED EXCEPTION GUARD FAILED");

        ppc::halt();
    }
#endif

    /// Pre-console fault record: the UART is not reachable until the TLB is
    /// programmed, so an early fault leaves its cause in RAM for the monitor.
    void dump_fault(astia::arch::ppc::fault_kind             kind,
                    const astia::arch::ppc::exception_frame& frame) {
        fault_dump[0] = frame.exception;
        fault_dump[1] = frame.srr0;
        fault_dump[2] = frame.srr1;
        fault_dump[3] = astia::arch::ppc::read_spr<62>();
        fault_dump[4] = astia::arch::ppc::read_spr<61>();
        fault_dump[5] = astia::arch::ppc::read_msr();
        fault_dump[6] = frame.interrupted_stack;
        fault_dump[7] = static_cast<astia::u32>(kind);

        astia::arch::ppc::halt();
    }

    /// The hint register is only trusted when it points at a plausible,
    /// aligned FDT inside the 32-bit effective address space.
    bool valid_dtb(astia::u32 address) {
        if (address == 0 || (address & 7u) != 0 || address > 0xfffffff0u)
            return false;

        const auto* bytes = reinterpret_cast<const astia::u8*>(address);

        return astia::core::be<astia::u32>::load(bytes) == 0xd00dfeed;
    }

#if !defined(ASTIA_PPC_GENERIC)
    void timer_handler(astia::arch::ppc::exception_frame&) {
        timer_ticks = timer_ticks + 1;

        if (console != nullptr) {
            console->write("ASTIA PPC BOOT: TIMER TICK ");
            console->write_hex(timer_ticks, 1);
            console->write_line("");
        }

        if (timer_ticks >= proof_ticks)
            astia::arch::ppc::timer::disable_decrementer();
        else
            astia::arch::ppc::timer::acknowledge(timer_reload);
    }

    // ---- interrupt-class return pair tests (#456) -----------------------
    //
    // Book E saves the interrupted image in the pair that belongs to the
    // interrupt class (e500 manual, Table 1-6 and the per-interrupt register
    // tables): SRR0/SRR1 for noncritical interrupts, CSRR0/CSRR1 for critical
    // ones (critical input, watchdog and - on the e500 - debug), and
    // MCSRR0/MCSRR1 for machine check.  The vector must detect user mode from
    // that pair, keep it in the frame and return through it (rfmci, or the
    // SRR copy with rfi when the CPU lacks rfmci).
    //
    // Checked here:
    //   - a live critical input from the MPIC (IVOR0, CSRR pair);
    //   - a live single-step debug interrupt (IVOR15, CSRR pair on the e500);
    //   - synthetic entries of every CSRR-class stub (IVOR0/12/15) and of
    //     the MCSRR stub (IVOR1), including a user-mode image, for what
    //     cannot be triggered safely: machine check has no source on this
    //     machine, and QEMU's Book E watchdog model never raises TSR[WIS]
    //     (hw/ppc/ppc_booke.c), so IVOR12 is entered synthetically too.

    constexpr astia::u32 msr_critical_interrupt =
        astia::arch::ppc::msr_critical_interrupt;
    constexpr astia::u32 msr_debug_interrupt = astia::arch::ppc::msr_debug_interrupt;
    constexpr astia::u32 msr_problem_state   = 0x00004000; // MSR[PR]

    constexpr astia::u32 spr_srr0   = 26;
    constexpr astia::u32 spr_srr1   = 27;
    constexpr astia::u32 spr_sprg3  = 275;
    constexpr astia::u32 spr_dbsr   = 304;
    constexpr astia::u32 spr_dbcr0  = 308;
    constexpr astia::u32 spr_csrr0  = 58;
    constexpr astia::u32 spr_csrr1  = 59;
    constexpr astia::u32 spr_mcsrr0 = 570;
    constexpr astia::u32 spr_mcsrr1 = 571;

    constexpr astia::u32 dbcr0_idm  = 0x40000000; // internal debug mode
    constexpr astia::u32 dbcr0_icmp = 0x08000000; // instruction completion
    constexpr astia::u32 dbsr_icmp  = 0x08000000;

    // MPIC window inside the mapped CCSR; QEMU wires both 16550s to IRQ 42
    // (hw/ppc/e500.c).  Per-source registers are 0x20 apart: +0x00 IVPR
    // (configuration), +0x10 IDR (destination) and +0x18 ILR (output).
    constexpr astia::u32 mpic_ccsr_offset       = 0x40000;
    constexpr astia::u32 mpic_serial_irq        = 42;
    constexpr astia::u32 mpic_ivpr_level        = 0x00400000;
    constexpr astia::u32 mpic_idr_cpu0_critical = 0x40000000;

    extern "C" char __text_start;
    extern "C" char __text_end;

    extern "C" void ppc_vector_0();
    extern "C" void ppc_vector_1();
    extern "C" void ppc_vector_12();
    extern "C" void ppc_vector_15();
    extern "C" void astia_ppc_probe_csrr(void (*vector)(), astia::u32 return_address,
                                         astia::u32 msr);
    extern "C" void astia_ppc_probe_mcsrr(void (*vector)(), astia::u32 return_address,
                                          astia::u32 msr);
    extern "C" astia::u32 astia_ppc_probe_sp;

    astia::u32 read_stack_pointer() {
        astia::u32 value = 0;

        asm volatile("mr %0, 1" : "=r"(value));

        return value;
    }

    bool in_kernel_text(astia::u32 address) {
        return address >= reinterpret_cast<astia::u32>(&__text_start) &&
               address < reinterpret_cast<astia::u32>(&__text_end);
    }

    volatile astia::u8* critical_ier = nullptr;

    volatile astia::u32 critical_count      = 0;
    volatile astia::u32 critical_exception  = 0;
    volatile astia::u32 critical_srr0       = 0;
    volatile astia::u32 critical_srr1       = 0;
    volatile astia::u32 critical_stack      = 0;
    volatile astia::u32 critical_handler_sp = 0;
    volatile astia::u32 critical_entry_msr  = 0;

    constexpr astia::u32 mask_critical_debug_external =
        msr_critical_interrupt | msr_debug_interrupt |
        astia::arch::ppc::msr_external_interrupt; // CE|DE|EE

    void critical_input_handler(astia::arch::ppc::exception_frame& frame) {
        // Book E enters a critical-class interrupt with CE, DE and EE clear
        // (e500 manual, Section 5.6 step 4); the prologue masks them again.
        critical_entry_msr  = astia::arch::ppc::read_msr();
        critical_exception  = frame.exception;
        critical_srr0       = frame.srr0;
        critical_srr1       = frame.srr1;
        critical_stack      = frame.interrupted_stack;
        critical_handler_sp = read_stack_pointer();

        // Mask THRE: the serial IRQ line drops and the MPIC critical
        // output follows, so the rfci does not immediately re-enter.
        if (critical_ier != nullptr)
            *critical_ier = 0;

        critical_count = critical_count + 1;
    }

    /// Live IVOR0: route the console UART's MPIC source to the CPU critical
    /// output, enable its transmitter interrupt, and take MSR[CE].
    void critical_input_check(astia::hw::uart16550& uart, astia::u32 uart_base) {
        namespace ppc = astia::arch::ppc;

        auto* const mpic = reinterpret_cast<volatile astia::u32*>(ccsr_effective_base +
                                                                  mpic_ccsr_offset);

        volatile astia::u32* const ivpr =
            mpic + (0x10000 + mpic_serial_irq * 0x20) / sizeof(astia::u32);
        volatile astia::u32* const idr =
            mpic + (0x10000 + mpic_serial_irq * 0x20 + 0x10) / sizeof(astia::u32);

        // Freescale MPIC variants differ: MPIC 2.0 selects the CPU critical
        // output in IDR[CI0], MPIC 4.2 selects it in ILR[INTTGT]=1 (QEMU's
        // ppce500 uses the 4.2 model).  IDR also carries the destination CPU
        // bit, and a zero IDR drops the interrupt before the output stage, so
        // keep CPU0 selected while offering the CI0 bit to the older model.
        volatile astia::u32* const ilr =
            mpic + (0x10000 + mpic_serial_irq * 0x20 + 0x18) / sizeof(astia::u32);

        critical_ier   = reinterpret_cast<volatile astia::u8*>(uart_base + 1);
        critical_count = 0;

        uart.write_line("ASTIA PPC BOOT: CRITICAL INPUT");

        ppc::set_handler(static_cast<astia::u32>(ppc::exception_number::critical_input),
                         critical_input_handler);

        *ivpr         = mpic_ivpr_level;
        *idr          = mpic_idr_cpu0_critical | 1;
        *ilr          = 1;    // critical output
        *critical_ier = 0x02; // THRE enable; the transmitter is empty.

        const astia::u32 wait_sp = read_stack_pointer();

        ppc::write_msr(ppc::read_msr() | msr_critical_interrupt);

        // The interrupt is taken at the mtmsr above; the bound only keeps a
        // lost interrupt from hanging the boot.
        for (astia::u32 spins = 0; critical_count == 0 && spins < 100000000u; ++spins) {
        }

        const astia::u32 seen_ivpr = *ivpr;
        const astia::u32 seen_idr  = *idr;
        const astia::u32 seen_msr  = ppc::read_msr();
        const astia::u32 seen_ier  = *critical_ier;
        const astia::u32 seen_iir = *reinterpret_cast<volatile astia::u8*>(uart_base + 2);
        const astia::u32 seen_lsr = *reinterpret_cast<volatile astia::u8*>(uart_base + 5);

        ppc::write_msr(ppc::read_msr() & ~msr_critical_interrupt);

        *critical_ier = 0;
        *idr          = 0;
        *ilr          = 0;
        *ivpr         = 0x80000000; // masked again

        const bool ok = critical_count == 1 && critical_exception == 0 &&
                        (critical_srr1 & msr_problem_state) == 0 &&
                        (critical_srr1 & msr_critical_interrupt) != 0 &&
                        (critical_entry_msr & mask_critical_debug_external) == 0 &&
                        (seen_msr & msr_critical_interrupt) != 0 &&
                        in_kernel_text(critical_srr0) && critical_stack == wait_sp &&
                        critical_handler_sp != 0;

        uart.write("critical: count=0x");
        uart.write_hex(critical_count, 2);
        uart.write(" srr0=0x");
        uart.write_hex(critical_srr0, 8);
        uart.write(" srr1=0x");
        uart.write_hex(critical_srr1, 8);
        uart.write(" entry=0x");
        uart.write_hex(critical_entry_msr & mask_critical_debug_external, 2);
        uart.write(" ce=0x");
        uart.write_hex((seen_msr & msr_critical_interrupt) != 0 ? 1 : 0, 1);
        uart.write_line("");

        if (!ok) {
            uart.write("critical: ivpr=0x");
            uart.write_hex(seen_ivpr, 8);
            uart.write(" idr=0x");
            uart.write_hex(seen_idr, 8);
            uart.write(" msr=0x");
            uart.write_hex(seen_msr, 8);
            uart.write(" ier=0x");
            uart.write_hex(seen_ier, 2);
            uart.write(" iir=0x");
            uart.write_hex(seen_iir, 2);
            uart.write(" lsr=0x");
            uart.write_hex(seen_lsr, 2);
            uart.write_line("");
            uart.write_line("ASTIA PPC BOOT: CRITICAL INPUT FAILED");

            ppc::halt();
        }

        uart.write_line("ASTIA PPC BOOT: CRITICAL INPUT OK");
    }

    volatile astia::u32 debug_count     = 0;
    volatile astia::u32 debug_exception = 0;
    volatile astia::u32 debug_srr0      = 0;
    volatile astia::u32 debug_srr1      = 0;
    volatile astia::u32 debug_entry_msr = 0;

    void debug_handler(astia::arch::ppc::exception_frame& frame) {
        // Debug is a critical-class interrupt on the e500 (CSRR pair), so
        // entry clears DE, CE and EE (e500 manual, Section 5.6 step 4).
        debug_entry_msr = astia::arch::ppc::read_msr();
        debug_exception = frame.exception;
        debug_srr0      = frame.srr0;
        debug_srr1      = frame.srr1;
        debug_entry_msr = astia::arch::ppc::read_msr();

        // Acknowledge the single-step event and stop stepping before the
        // return re-enables MSR[DE].
        astia::arch::ppc::write_spr<spr_dbsr>(dbsr_icmp);
        astia::arch::ppc::write_spr<spr_dbcr0>(astia::arch::ppc::read_spr<spr_dbcr0>() &
                                               ~dbcr0_icmp);
        astia::arch::ppc::instruction_sync();

        debug_count = debug_count + 1;
    }

    /// Live IVOR15: enable instruction-completion single step and take the
    /// debug interrupt it raises after the mtmsr.
    void debug_interrupt_check(astia::hw::uart16550& uart) {
        namespace ppc = astia::arch::ppc;

        const astia::u32 saved_dbcr0 = ppc::read_spr<spr_dbcr0>();

        debug_count     = 0;
        debug_entry_msr = 0;

        uart.write_line("ASTIA PPC BOOT: DEBUG INTERRUPT");

        ppc::set_handler(static_cast<astia::u32>(ppc::exception_number::debug),
                         debug_handler);

        ppc::write_spr<spr_dbcr0>(saved_dbcr0 | dbcr0_idm | dbcr0_icmp);
        ppc::write_msr(ppc::read_msr() | msr_debug_interrupt);

        // Execution only reaches this point through the handler's rfci,
        // which restores MSR[DE] from CSRR1.
        const astia::u32 seen_msr = ppc::read_msr();

        ppc::write_msr(seen_msr & ~msr_debug_interrupt);
        ppc::write_spr<spr_dbcr0>(saved_dbcr0);

        // A debug interrupt is critical-class: hardware entry clears CE, DE
        // and EE (e500 manual, Section 5.6 step 4), which the CE/DE masking
        // work must not regress.  The rfci restores CSRR from the frame, so
        // the pair still holds the interrupted image afterwards.
        const bool ok = debug_count == 1 && debug_exception == 15 &&
                        (debug_srr1 & msr_problem_state) == 0 &&
                        (debug_srr1 & msr_debug_interrupt) != 0 &&
                        (debug_entry_msr & mask_critical_debug_external) == 0 &&
                        in_kernel_text(debug_srr0) &&
                        astia::arch::ppc::read_spr<spr_csrr0>() == debug_srr0 &&
                        astia::arch::ppc::read_spr<spr_csrr1>() == debug_srr1;

        uart.write("debug: count=0x");
        uart.write_hex(debug_count, 2);
        uart.write(" srr0=0x");
        uart.write_hex(debug_srr0, 8);
        uart.write(" srr1=0x");
        uart.write_hex(debug_srr1, 8);
        uart.write(" entry=0x");
        uart.write_hex(debug_entry_msr & mask_critical_debug_external, 2);
        uart.write(" de=0x");
        uart.write_hex((seen_msr & msr_debug_interrupt) != 0 ? 1 : 0, 1);
        uart.write_line("");

        if (!ok) {
            uart.write_line("ASTIA PPC BOOT: DEBUG INTERRUPT FAILED");

            ppc::halt();
        }

        uart.write_line("ASTIA PPC BOOT: DEBUG INTERRUPT OK");
    }

    volatile astia::u32 noncritical_entry_msr = 0;
    volatile astia::u32 noncritical_count     = 0;

    void noncritical_probe_handler(astia::arch::ppc::exception_frame&) {
        noncritical_entry_msr = astia::arch::ppc::read_msr();

        astia::arch::ppc::timer::disable_decrementer();

        noncritical_count = noncritical_count + 1;
    }

    /// The noncritical class leaves MSR[CE]/[DE] unchanged on entry, unlike
    /// the critical class (e500 manual, Section 5.6 step 4).  Take one
    /// decrementer tick with MSR[CE] set: the vector prologue must have
    /// masked it before the handler, and rfi must restore it from SRR1.
    void noncritical_mask_check(astia::hw::uart16550& uart) {
        namespace ppc = astia::arch::ppc;

        uart.write_line("ASTIA PPC BOOT: NONCRITICAL MASK");

        ppc::set_handler(static_cast<astia::u32>(ppc::exception_number::decrementer),
                         noncritical_probe_handler);

        noncritical_entry_msr = 0;
        noncritical_count     = 0;

        ppc::timer::acknowledge(timer_reload);
        ppc::timer::enable_decrementer();
        ppc::write_msr(ppc::read_msr() | msr_critical_interrupt);
        ppc::timer::enable_external_interrupt();

        // The tick is taken at the mtmsr above; the bound only keeps a lost
        // interrupt from hanging the boot.
        for (astia::u32 spins = 0; noncritical_count == 0 && spins < 100000000u;
             ++spins) {
        }

        ppc::timer::disable_external_interrupt();

        const astia::u32 seen_msr = ppc::read_msr();

        ppc::write_msr(seen_msr & ~msr_critical_interrupt);

        const astia::u32 entry =
            noncritical_entry_msr & (msr_critical_interrupt | msr_debug_interrupt);

        const bool ok = noncritical_count == 1 && entry == 0 &&
                        (seen_msr & msr_critical_interrupt) != 0;

        uart.write("noncritical: count=0x");
        uart.write_hex(noncritical_count, 2);
        uart.write(" entry=0x");
        uart.write_hex(entry, 2);
        uart.write(" ce=0x");
        uart.write_hex((seen_msr & msr_critical_interrupt) != 0 ? 1 : 0, 1);
        uart.write_line("");

        if (!ok) {
            uart.write_line("ASTIA PPC BOOT: NONCRITICAL MASK FAILED");

            ppc::halt();
        }

        uart.write_line("ASTIA PPC BOOT: NONCRITICAL MASK OK");
    }

    enum probe_stage : astia::u32 {
        probe_idle = 0,
        probe_stage_csrr_kernel,
        probe_stage_csrr_user,
        probe_stage_mcsrr,
    };

    alignas(16) astia::u8 probe_stack[16 * 1024];

    volatile astia::u32 probe_stage             = probe_idle;
    volatile astia::u32 probe_count             = 0;
    volatile astia::u32 probe_exception         = 0;
    volatile astia::u32 probe_srr0              = 0;
    volatile astia::u32 probe_srr1              = 0;
    volatile astia::u32 probe_return_kind       = 0;
    volatile astia::u32 probe_interrupted_stack = 0;
    volatile astia::u32 probe_handler_sp        = 0;
    volatile astia::u32 probe_entry_msr         = 0;
    volatile astia::u32 probe_continued         = 0;

    void probe_handler(astia::arch::ppc::exception_frame& frame) {
        // The stub enters with MSR[CE,DE] set; the vector prologue must have
        // masked both before any handler code runs.
        probe_entry_msr         = astia::arch::ppc::read_msr();
        probe_exception         = frame.exception;
        probe_srr0              = frame.srr0;
        probe_srr1              = frame.srr1;
        probe_return_kind       = frame.return_kind;
        probe_interrupted_stack = frame.interrupted_stack;
        probe_handler_sp        = read_stack_pointer();
        probe_count             = probe_count + 1;

        // The user-mode case primed CSRR1[PR] to prove the stack switch;
        // return to supervisor mode so the continuation runs in the kernel.
        if (probe_stage == probe_stage_csrr_user)
            frame.srr1 = frame.srr1 & ~msr_problem_state;
    }

    void probe_continue() {
        probe_continued = 1;
    }

    /// The primed image for a synthetic entry.  CE and DE stay in it so the
    /// vector's entry mask is observable (the stub sets them in the live MSR
    /// too) and the return instruction's restore can be checked; EE is
    /// dropped so the continuation does not open external interrupts.
    astia::u32 probe_msr() {
        return (astia::arch::ppc::read_msr() &
                ~astia::arch::ppc::msr_external_interrupt) |
               msr_critical_interrupt | msr_debug_interrupt;
    }

    /// Enter the CSRR vector stub for `exception` synthetically, as a
    /// critical interrupt would, and return through rfci.  With `user` the
    /// primed CSRR1 has MSR[PR], which must select the SPRG3 kernel stack for
    /// the frame.
    bool probe_csrr(astia::u32 exception, void (*vector)(), bool user,
                    astia::hw::uart16550& uart) {
        namespace ppc = astia::arch::ppc;

        const astia::u32 saved_srr0  = ppc::read_spr<spr_srr0>();
        const astia::u32 saved_srr1  = ppc::read_spr<spr_srr1>();
        const astia::u32 saved_sprg3 = ppc::read_spr<spr_sprg3>();
        const astia::u32 msr         = probe_msr();
        const astia::u32 image_msr   = user ? (msr | msr_problem_state) : msr;

        probe_stage     = user ? probe_stage_csrr_user : probe_stage_csrr_kernel;
        probe_count     = 0;
        probe_continued = 0;

        if (user)
            ppc::write_spr<spr_sprg3>(reinterpret_cast<astia::u32>(probe_stack) +
                                      sizeof probe_stack);

        const astia::u32 call_sp = read_stack_pointer();

        astia_ppc_probe_csrr(vector, reinterpret_cast<astia::u32>(&probe_continue),
                             image_msr);

        const astia::u32 csrr_kind = static_cast<astia::u32>(ppc::return_register::csrr);

        // rfci restored the image: CE/DE are live again.  Check that, then
        // close them before the next probe.
        const astia::u32 returned_msr = ppc::read_msr();

        ppc::write_msr(returned_msr & ~(msr_critical_interrupt | msr_debug_interrupt));

        bool ok =
            probe_count == 1 && probe_exception == exception &&
            probe_return_kind == csrr_kind &&
            probe_srr0 == reinterpret_cast<astia::u32>(&probe_continue) &&
            probe_srr1 == image_msr && probe_continued != 0 &&
            (probe_entry_msr & (msr_critical_interrupt | msr_debug_interrupt)) == 0 &&
            (returned_msr & (msr_critical_interrupt | msr_debug_interrupt)) ==
                (image_msr & (msr_critical_interrupt | msr_debug_interrupt)) &&
            ppc::read_spr<spr_csrr0>() == probe_srr0 &&
            ppc::read_spr<spr_csrr1>() == msr &&
            ppc::read_spr<spr_srr0>() == saved_srr0 &&
            ppc::read_spr<spr_srr1>() == saved_srr1;

        if (user) {
            const astia::u32 stack_base = reinterpret_cast<astia::u32>(probe_stack);

            ok = ok && probe_interrupted_stack == astia_ppc_probe_sp &&
                 probe_handler_sp > stack_base &&
                 probe_handler_sp <= stack_base + sizeof probe_stack;
        }

        if (!ok) {
            uart.write("probe-csrr: exc=0x");
            uart.write_hex(exception, 2);
            uart.write(" user=0x");
            uart.write_hex(user ? 1 : 0, 1);
            uart.write(" count=0x");
            uart.write_hex(probe_count, 1);
            uart.write(" exc=0x");
            uart.write_hex(probe_exception, 2);
            uart.write(" ret=0x");
            uart.write_hex(probe_return_kind, 1);
            uart.write(" srr0=0x");
            uart.write_hex(probe_srr0, 8);
            uart.write(" srr1=0x");
            uart.write_hex(probe_srr1, 8);
            uart.write(" cont=0x");
            uart.write_hex(probe_continued, 1);
            uart.write(" intr=0x");
            uart.write_hex(probe_interrupted_stack, 8);
            uart.write(" call=0x");
            uart.write_hex(call_sp, 8);
            uart.write(" probesp=0x");
            uart.write_hex(astia_ppc_probe_sp, 8);
            uart.write(" hsp=0x");
            uart.write_hex(probe_handler_sp, 8);
            uart.write(" csrr0=0x");
            uart.write_hex(ppc::read_spr<spr_csrr0>(), 8);
            uart.write(" csrr1=0x");
            uart.write_hex(ppc::read_spr<spr_csrr1>(), 8);
            uart.write(" srr0=0x");
            uart.write_hex(ppc::read_spr<spr_srr0>(), 8);
            uart.write(" srr1=0x");
            uart.write_hex(ppc::read_spr<spr_srr1>(), 8);
            uart.write(" image=0x");
            uart.write_hex(image_msr, 8);
            uart.write_line("");
        }

        ppc::write_spr<spr_sprg3>(saved_sprg3);

        return ok;
    }

    /// Enter the MCSRR vector stub synthetically and return through the
    /// machine-check pair - rfmci when the CPU has it, otherwise the SRR copy
    /// with rfi.  The e500 has no safely triggerable machine check, so this is
    /// the only way to exercise the MCSRR capture on QEMU.
    bool probe_mcsrr() {
        namespace ppc = astia::arch::ppc;

        const astia::u32 msr = probe_msr();

        // The probe image is left in MCSRR by both return paths and, on the
        // rfi fallback, in SRR too: save every pair and put it back after.
        const astia::u32 saved_srr0   = ppc::read_spr<spr_srr0>();
        const astia::u32 saved_srr1   = ppc::read_spr<spr_srr1>();
        const astia::u32 saved_mcsrr0 = ppc::read_spr<spr_mcsrr0>();
        const astia::u32 saved_mcsrr1 = ppc::read_spr<spr_mcsrr1>();

        probe_stage     = probe_stage_mcsrr;
        probe_count     = 0;
        probe_continued = 0;

        astia_ppc_probe_mcsrr(ppc_vector_1, reinterpret_cast<astia::u32>(&probe_continue),
                              msr);

        const astia::u32 mcsrr_kind =
            static_cast<astia::u32>(ppc::return_register::mcsrr);

        const astia::u32 returned_msr = ppc::read_msr();

        ppc::write_msr(returned_msr & ~(msr_critical_interrupt | msr_debug_interrupt));

        bool ok =
            probe_count == 1 && probe_exception == 1 && probe_return_kind == mcsrr_kind &&
            probe_srr0 == reinterpret_cast<astia::u32>(&probe_continue) &&
            probe_srr1 == msr && probe_continued != 0 &&
            (probe_entry_msr & (msr_critical_interrupt | msr_debug_interrupt)) == 0 &&
            (returned_msr & (msr_critical_interrupt | msr_debug_interrupt)) ==
                (msr & (msr_critical_interrupt | msr_debug_interrupt)) &&
            ppc::read_spr<spr_mcsrr0>() == probe_srr0 &&
            ppc::read_spr<spr_mcsrr1>() == msr;

        // rfmci leaves SRR alone; the documented rfi fallback overwrites it
        // with the machine-check image, so only the rfmci path can assert
        // preservation, while the fallback must have copied the image.
        if (ppc::rfmci_available())
            ok = ok && ppc::read_spr<spr_srr0>() == saved_srr0 &&
                 ppc::read_spr<spr_srr1>() == saved_srr1;
        else
            ok = ok && ppc::read_spr<spr_srr0>() == probe_srr0 &&
                 ppc::read_spr<spr_srr1>() == msr;

        ppc::write_spr<spr_srr0>(saved_srr0);
        ppc::write_spr<spr_srr1>(saved_srr1);
        ppc::write_spr<spr_mcsrr0>(saved_mcsrr0);
        ppc::write_spr<spr_mcsrr1>(saved_mcsrr1);

        return ok;
    }

    void return_pair_check(astia::hw::uart16550& uart) {
        namespace ppc = astia::arch::ppc;

        uart.write_line("ASTIA PPC BOOT: RETURN PAIR CAPTURE");

        ppc::set_handler(static_cast<astia::u32>(ppc::exception_number::critical_input),
                         probe_handler);
        ppc::set_handler(static_cast<astia::u32>(ppc::exception_number::watchdog),
                         probe_handler);
        ppc::set_handler(static_cast<astia::u32>(ppc::exception_number::debug),
                         probe_handler);
        ppc::set_handler(static_cast<astia::u32>(ppc::exception_number::machine_check),
                         probe_handler);

        const bool csrr      = probe_csrr(0, ppc_vector_0, false, uart);
        const bool csrr_user = probe_csrr(0, ppc_vector_0, true, uart);
        const bool wdt       = probe_csrr(12, ppc_vector_12, false, uart);
        const bool dbg       = probe_csrr(15, ppc_vector_15, false, uart);
        const bool mcsrr     = probe_mcsrr();

        uart.write("return-pair: csrr=0x");
        uart.write_hex(csrr ? 1 : 0, 1);
        uart.write(" user=0x");
        uart.write_hex(csrr_user ? 1 : 0, 1);
        uart.write(" wdt=0x");
        uart.write_hex(wdt ? 1 : 0, 1);
        uart.write(" dbg=0x");
        uart.write_hex(dbg ? 1 : 0, 1);
        uart.write(" mcsrr=0x");
        uart.write_hex(mcsrr ? 1 : 0, 1);
        uart.write(" rfmci=0x");
        uart.write_hex(ppc::rfmci_available() ? 1 : 0, 1);
        uart.write_line("");

        if (!csrr || !csrr_user || !wdt || !dbg || !mcsrr) {
            uart.write_line("ASTIA PPC BOOT: RETURN PAIR CAPTURE FAILED");

            ppc::halt();
        }

        uart.write_line("ASTIA PPC BOOT: RETURN PAIR CAPTURE OK");
    }
#endif

    void print_fault_frame(const char*                              label,
                           const astia::arch::ppc::exception_frame& frame,
                           bool                                     live_registers) {
        console->write(label);
        console->write(": exception=0x");
        console->write_hex(frame.exception, 2);
        console->write(" srr0=0x");
        console->write_hex(frame.srr0, 8);
        console->write(" srr1=0x");
        console->write_hex(frame.srr1, 8);

        // DEAR/ESR describe the fault the CPU last took: they belong to the
        // inner frame only, the outer one was overwritten.
        if (live_registers) {
            console->write(" esr=0x");
            console->write_hex(astia::arch::ppc::read_spr<62>(), 8);
            console->write(" dear=0x");
            console->write_hex(astia::arch::ppc::read_spr<61>(), 8);
        }

        console->write_line("");
    }

    void fault_reporter(astia::arch::ppc::fault_kind             kind,
                        const astia::arch::ppc::exception_frame& frame) {
        using astia::arch::ppc::fault_kind;

        if (console == nullptr)
            return;

        if (kind == fault_kind::nested_outer) {
            console->write_line("ASTIA PPC PANIC: NESTED EXCEPTION");
            print_fault_frame("nested-outer", frame, false);

            return;
        }

        print_fault_frame(kind == fault_kind::nested_inner ? "nested-inner" : "fault",
                          frame, true);

        if (kind == fault_kind::nested_inner)
            console->write_line("ASTIA PPC PANIC: NESTED EXCEPTION HALT");
    }

    void print_range(astia::hw::uart16550& uart, const char* label,
                     const astia::boot::ppc::virt::address_range& value) {
        uart.write(label);
        uart.write("base=0x");
        uart.write_hex(value.base, 9);
        uart.write(" size=0x");
        uart.write_hex(value.size, 9);
        uart.write_line("");
    }

#if defined(ASTIA_PPC_GENERIC)
    /// Diagnostic console from the first generic-kernel instruction: the
    /// NS16550 is already mapped, so kernel log output does not wait for the
    /// dev subsystem's tty driver.
    class early_console_backend final : public astia::dev::console_backend {
        public:
        explicit early_console_backend(astia::hw::uart16550& uart) : uart_(uart) {}

        bool write_byte(astia::u8 byte) override {
            const char text[2] = {static_cast<char>(byte), '\0'};

            uart_.write(text);

            return true;
        }

        private:
        astia::hw::uart16550& uart_;
    };

    astia::boot::boot_info generic_info;
    bool                   generic_heap_available = false;

    /// Translate the ppce500 FDT handoff into the bootloader-agnostic boot
    /// info.  The heap window is carved out of the usable RAM region so the
    /// frame allocator and the heap never own the same frames; the DTB is
    /// loader-owned boot data the allocator must keep.
    void publish_generic_info(const astia::boot::ppc::virt::boot_info& info,
                              astia::u32                               dtb_address) {
        namespace early = astia::boot::ppc::virt::early;

        generic_info = {};

        const astia::u64 ram_base = info.memory[0].base;
        const astia::u64 ram_size = info.memory[0].size;
        const astia::u64 heap_end = early::heap_base + early::heap_bytes;

        if (ram_base <= early::heap_base && heap_end <= ram_base + ram_size) {
            generic_info.memory.try_add(ram_base, early::heap_base - ram_base,
                                        astia::mm::memory_type::usable);
            generic_info.memory.try_add(early::heap_base, early::heap_bytes,
                                        astia::mm::memory_type::reserved);
            generic_info.memory.try_add(heap_end, ram_base + ram_size - heap_end,
                                        astia::mm::memory_type::usable);

            generic_heap_available = true;
        }
        else {
            generic_info.memory.try_add(ram_base, ram_size,
                                        astia::mm::memory_type::usable);

            generic_heap_available = false;
        }

        if (info.dtb_size != 0)
            generic_info.boot_data = {dtb_address, info.dtb_size};

        if (info.initrd_end > info.initrd_start)
            generic_info.initrd = {info.initrd_start,
                                   info.initrd_end - info.initrd_start};
    }
#endif
} // namespace

#if defined(ASTIA_PPC_GENERIC)
namespace astia::boot::ppc::virt::early {
    const astia::boot::boot_info& info() {
        return generic_info;
    }

    bool heap_available() {
        return generic_heap_available;
    }
} // namespace astia::boot::ppc::virt::early
#endif

extern "C" void astia_ppc_early_main(astia::u32 dtb_hint) {
    using namespace astia::boot::ppc::virt;
    namespace ppc_tlb   = astia::arch::ppc::tlb;
    namespace ppc_timer = astia::arch::ppc::timer;

    boot_info info{};

    info.dtb_address = dtb_hint;

    astia::arch::ppc::install_vectors();
    astia::arch::ppc::set_fault_reporter(dump_fault);

    error parse_error = error::bad_window;

    if (valid_dtb(dtb_hint)) {
        const auto* blob = reinterpret_cast<const astia::u8*>(dtb_hint);

        info.dtb_size = astia::core::be<astia::u32>::load(blob + 4);
        parse_error   = astia::boot::ppc::fdt::parse(blob, dtb_window_size, info);
    }

    // Documented platform fallbacks: the DTB is preferred, but a diagnostic
    // must still be possible when it is missing or malformed.
    if (info.memory_count == 0) {
        info.memory[0]    = {0, fallback_ram_size};
        info.memory_count = 1;
    }

    if (info.ccsr.size == 0)
        info.ccsr = {ccsr_physical_base, ccsr_size};

    if (info.uart.size == 0)
        info.uart = {info.ccsr.base + uart_offset, 0x100};

    if (info.uart_clock_hz == 0)
        info.uart_clock_hz = uart_clock_hz;

    if (info.timebase_hz == 0)
        info.timebase_hz = timebase_hz;

    // The console must fall inside the device window that gets mapped.  The
    // ppce500 SoC has a single range; a multi-range bus could place the UART
    // in another one, so map the 1 MiB region around it in that case.
    if (info.uart.base < info.ccsr.base ||
        info.uart.base + info.uart.size > info.ccsr.base + info.ccsr.size) {
        info.ccsr.base = info.uart.base & ~astia::u64{0xfffff};
        info.ccsr.size = 0x00100000;
    }

    // The DTB lives in RAM and the console is behind the 36-bit CCSR, so the
    // first translation map covers both before anything is printed.  TS=0
    // windows go in first: they serve real-mode accesses during setup and
    // exception handlers, which Book E enters with MSR[IS] (and possibly
    // MSR[DS]) cleared.  TS=1 windows then serve normal execution once both
    // MSR bits are on.
    //
    // The generic kernel reserves the heap window for itself, so the kernel's
    // own (TS=1) direct map leaves it out: the heap step installs it with TLB1
    // large pages instead of asking for one 4 KiB translation per heap page.
    // The TS=0 map stays complete so an exception handler can always reach
    // kernel data.
    const auto map_ram = [&info](bool address_space_one) {
        astia::u64 base = info.memory[0].base;
        astia::u64 size = info.memory[0].size;

#if defined(ASTIA_PPC_GENERIC)
        namespace early = astia::boot::ppc::virt::early;

        const astia::u64 heap_start = early::heap_base;
        const astia::u64 heap_end   = early::heap_base + early::heap_bytes;

        if (address_space_one && base <= heap_start && heap_end <= base + size)
            return ppc_tlb::map_region(base, base, heap_start - base, false,
                                       address_space_one) &&
                   ppc_tlb::map_region(heap_end, heap_end, base + size - heap_end, false,
                                       address_space_one);
#endif

        return ppc_tlb::map_region(base, base, size, false, address_space_one);
    };

    if (!map_ram(false) ||
        !ppc_tlb::map_region(ccsr_effective_base, info.ccsr.base, info.ccsr.size, true,
                             false) ||
        !map_ram(true) ||
        !ppc_tlb::map_region(ccsr_effective_base, info.ccsr.base, info.ccsr.size, true,
                             true))
        astia::arch::ppc::halt();

    ppc_tlb::synchronize();
    ppc_tlb::enable_translation();

    const astia::u32 uart_base =
        ccsr_effective_base + static_cast<astia::u32>(info.uart.base - info.ccsr.base);

    astia::hw::uart16550 uart{uart_base};

    uart.initialize(info.uart_clock_hz);

    console = &uart;

    uart.write_line("ASTIA PPC BOOT: EARLY STAGE");
    uart.write_line("ASTIA PPC BOOT: MMU ON");

    // Ask the CPU whether it implements rfmci (machine-check return) and
    // publish the answer for the vector restore path.  Translation is on and
    // the vectors are installed, so the recovery path can run.
    astia::arch::ppc::detect_rfmci();

    uart.write("dtb: address=0x");
    uart.write_hex(dtb_hint, 8);
    uart.write(" size=0x");
    uart.write_hex(info.dtb_size, 8);
    uart.write(" parse=0x");
    uart.write_hex(static_cast<astia::u32>(parse_error), 2);
    uart.write(" (");
    uart.write(describe(parse_error));
    uart.write_line(")");

    print_range(uart, "memory: ", info.memory[0]);
    print_range(uart, "ccsr: ", info.ccsr);
    print_range(uart, "uart: ", info.uart);
    print_range(uart, "initrd: ",
                {info.initrd_start, info.initrd_end > info.initrd_start
                                        ? info.initrd_end - info.initrd_start
                                        : 0});

    uart.write("uart: ea=0x");
    uart.write_hex(uart_base, 8);
    uart.write(" clock=0x");
    uart.write_hex(info.uart_clock_hz, 8);
    uart.write_line("");

    uart.write("timebase: 0x");
    uart.write_hex(info.timebase_hz, 8);
    uart.write(" msr=0x");
    uart.write_hex(astia::arch::ppc::read_msr(), 8);
    uart.write(" tlb-entries=0x");
    uart.write_hex(ppc_tlb::used_entries(), 2);
    uart.write_line("");

    ppc_timer::set_frequency(info.timebase_hz);

    astia::arch::ppc::install_vectors();
    astia::arch::ppc::set_fault_reporter(fault_reporter);
    uart.write_line("ASTIA PPC BOOT: EXCEPTION VECTORS");

#if defined(ASTIA_PPC_GENERIC)
    // Hand the loader seed to the entropy source before any userspace can
    // ask for random bytes: getrandom() is EAGAIN until a strong source
    // seeds the CSPRNG, and libc's arc4random aborts on that failure.
    uart.write("rng-seed: length=0x");
    uart.write_hex(info.rng_seed_length, 2);
    uart.write_line("");

    astia::arch::ppc::install_boot_random_seed(info.rng_seed, info.rng_seed_length);

    // Hand the NS16550 window to the platform pio bus before the generic
    // 16550 tty driver initializes, then enter the generic kernel.
    astia::plat::ppc_e500::set_console_base(uart_base);

    // The PCI host bridge is described by the /pci node: its CCSR register
    // window, the PCI/CPU memory window and the INTx interrupt-map.  The
    // platform programs the address-translation windows (nothing else has
    // with a -kernel boot) and publishes config space, BAR mapping and INTx.
    //
    // Only from a handoff the parser vouched for: after a failed walk or a
    // rejected interrupt-map the /pci fields are partial, and programming
    // real address windows from half-read properties would target arbitrary
    // physical addresses.  A missing memory or console node does not
    // invalidate the PCI data.
    const bool pci_handoff_complete = parse_error == error::none ||
                                      parse_error == error::missing_memory ||
                                      parse_error == error::missing_console;

    if (pci_handoff_complete && info.pci.present && info.pci.reg.size != 0 &&
        info.memory_count != 0) {
        const astia::boot::ppc::virt::pci_range* memory_range =
            astia::boot::ppc::virt::memory_range(info.pci);
        if (memory_range != nullptr) {
            astia::plat::ppc_e500::pci_host_parameters parameters{};

            parameters.ccsr_effective_base = ccsr_effective_base;
            parameters.ccsr_physical_base  = info.ccsr.base;
            parameters.ccsr_size           = info.ccsr.size;
            parameters.reg_physical_base   = info.pci.reg.base;
            parameters.reg_size            = info.pci.reg.size;
            parameters.mmio_child_base     = memory_range->child;
            parameters.mmio_parent_base    = memory_range->parent;
            parameters.mmio_size           = memory_range->size;
            parameters.mpic_physical_base  = info.pci.mpic.base;
            parameters.mpic_size           = info.pci.mpic.size;
            parameters.ram_base            = info.memory[0].base;
            parameters.ram_size            = info.memory[0].size;
            parameters.intx                = &info.pci.intx;

            const bool configured = astia::plat::ppc_e500::configure_pci(parameters);

            uart.write("pci: reg=0x");
            uart.write_hex(static_cast<astia::u32>(parameters.reg_physical_base), 8);
            uart.write(" mmio=0x");
            uart.write_hex(static_cast<astia::u32>(memory_range->child), 8);
            uart.write("+0x");
            uart.write_hex(static_cast<astia::u32>(memory_range->size), 8);
            uart.write(" intx=0x");
            uart.write_hex(info.pci.intx.count, 2);
            uart.write(" configured=0x");
            uart.write_hex(configured ? 1u : 0u, 2);
            uart.write_line("");

            if (configured) {
                // Prove IVOR4 delivery, IACK/EOI and the source register
                // readback without needing NIC traffic: a software IPI whose
                // vector names a probe line must dispatch it.
                astia::arch::ppc::mpic::delivery_probe probe{};

                const bool probed = astia::arch::ppc::mpic::probe_delivery(probe);

                uart.write("mpic: probe=");
                uart.write_hex(probed ? 1u : 0u, 1);
                uart.write(" ack=0x");
                uart.write_hex(static_cast<astia::u32>(probe.ack), 4);
                uart.write(" spurious=0x");
                uart.write_hex(static_cast<astia::u32>(probe.spurious), 4);
                uart.write(" gcr=0x");
                uart.write_hex(static_cast<astia::u32>(probe.gcr), 8);
                uart.write(" ctpr=0x");
                uart.write_hex(static_cast<astia::u32>(probe.ctpr), 8);
                uart.write(" ivpr=0x");
                uart.write_hex(static_cast<astia::u32>(probe.source.ivpr), 8);
                uart.write(" idr=0x");
                uart.write_hex(static_cast<astia::u32>(probe.source.idr), 8);
                uart.write(" ilr=0x");
                uart.write_hex(static_cast<astia::u32>(probe.source.ilr), 8);
                uart.write(" enabled=0x");
                uart.write_hex(static_cast<astia::u32>(probe.enabled.ivpr), 8);
                uart.write(" masked=0x");
                uart.write_hex(static_cast<astia::u32>(probe.masked.ivpr), 8);
                uart.write_line("");
            }
        }
    }

    publish_generic_info(info, dtb_hint);

    early_console_backend early_console{uart};

    astia::dev::register_console("/dev/console", &early_console);

    uart.write_line("ASTIA PPC BOOT: GENERIC KERNEL");

    kmain_entry(nullptr);

    astia::arch::ppc::halt();
#else
    astia::arch::ppc::set_handler(
        static_cast<astia::u32>(astia::arch::ppc::exception_number::decrementer),
        timer_handler);

    // Roughly 15 ms at the ppce500 timebase.  A shift avoids the 32-bit
    // divide helper in the purely diagnostic interval computation.
    timer_reload = info.timebase_hz >> 6;

    ppc_timer::acknowledge(timer_reload);
    ppc_timer::enable_decrementer();

    uart.write("timer: reload=0x");
    uart.write_hex(timer_reload, 8);
    uart.write_line("");
    uart.write_line("ASTIA PPC BOOT: TIMER ARMED");

    ppc_timer::enable_external_interrupt();

    while (timer_ticks < proof_ticks) {
        asm volatile("nop");
    }

    uart.write_line("ASTIA PPC BOOT: TIMER PROOF OK");

    ppc_timer::disable_external_interrupt();

    noncritical_mask_check(uart);
    critical_input_check(uart, uart_base);
    debug_interrupt_check(uart);
    return_pair_check(uart);

    tlb0_isolation_check(uart);
    page_map_kernel_half_check(uart);
    nested_exception_check(uart);

    astia::arch::ppc::halt();
#endif
}
