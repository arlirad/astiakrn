#include <astia/arch/page_map.hpp>
#include <astia/boot/ppc/virt.hpp>
#include <astia/common.hpp>
#include <astia/core/endian.hpp>
#include <astia/hw/uart16550.hpp>

#include "board.hpp"
#include "cpu.hpp"
#include "early_boot.hpp"
#include "exception.hpp"
#include "platform.hpp"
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
    /// window, which is the exact ordering the issue describes.  On ppc32 a
    /// kernel mapping is a supervisor TLB1 window with no PID/TID, so the
    /// child resolves it through the hardware TLB.  An orphan map that never
    /// had a parent link resolves it too, which shows the result comes from
    /// global TLB1 state and not from publish_kernel_entry() walking a
    /// parent/child chain.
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
        page_map child  = page_map::create(parent);
        page_map orphan = page_map::create(nullptr);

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

        const astia::paddr_t parent_sees = parent->translate(window);
        const astia::paddr_t child_sees  = child.translate(window);
        const astia::paddr_t orphan_sees = orphan.translate(window);

        astia::arch::kernel_page_map()->activate();

        const bool unmapped = parent->unmap(window);

        uart.write("page-map: child=0x");
        uart.write_hex(child.address_space_id(), 2);
        uart.write(" parent-translate=0x");
        uart.write_hex(parent_sees, 8);
        uart.write(" child-translate=0x");
        uart.write_hex(child_sees, 8);
        uart.write(" orphan-translate=0x");
        uart.write_hex(orphan_sees, 8);
        uart.write_line("");

        if (!ok || child.address_space_id() == 0 || parent_sees != backing_phys ||
            child_sees != backing_phys || orphan_sees != backing_phys || !unmapped) {
            uart.write_line("ASTIA PPC BOOT: PAGE MAP KERNEL-HALF FAILED");

            astia::arch::ppc::halt();
        }

        uart.write_line("ASTIA PPC BOOT: PAGE MAP KERNEL-HALF OK");
    }
#endif

    /// Pre-console fault record: the UART is not reachable until the TLB is
    /// programmed, so an early fault leaves its cause in RAM for the monitor.
    void dump_fault(const astia::arch::ppc::exception_frame& frame) {
        fault_dump[0] = frame.exception;
        fault_dump[1] = astia::arch::ppc::read_spr<26>();
        fault_dump[2] = astia::arch::ppc::read_spr<27>();
        fault_dump[3] = astia::arch::ppc::read_spr<62>();
        fault_dump[4] = astia::arch::ppc::read_spr<61>();
        fault_dump[5] = astia::arch::ppc::read_msr();
        fault_dump[6] = frame.interrupted_stack;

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
#endif

    void fault_reporter(const astia::arch::ppc::exception_frame& frame) {
        if (console == nullptr)
            return;

        console->write("fault: exception=0x");
        console->write_hex(frame.exception, 2);
        console->write(" srr0=0x");
        console->write_hex(astia::arch::ppc::read_spr<26>(), 8);
        console->write(" srr1=0x");
        console->write_hex(astia::arch::ppc::read_spr<27>(), 8);
        console->write(" esr=0x");
        console->write_hex(astia::arch::ppc::read_spr<62>(), 8);
        console->write(" dear=0x");
        console->write_hex(astia::arch::ppc::read_spr<61>(), 8);
        console->write_line("");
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
    // Hand the NS16550 window to the platform pio bus before the generic
    // 16550 tty driver initializes, then enter the generic kernel.
    astia::plat::ppc_e500::set_console_base(uart_base);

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

    tlb0_isolation_check(uart);
    page_map_kernel_half_check(uart);

    astia::arch::ppc::halt();
#endif
}
