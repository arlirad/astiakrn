#include <astia/arch/cpu.hpp>
#include <astia/arch/entropy.hpp>
#include <astia/arch/page_flags.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/pci_intx.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/boot.hpp>
#include <astia/boot/riscv64/fdt.hpp>
#include <astia/common.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/uart16550.hpp>
#include <astia/mm/memory_map.hpp>

#include "board.hpp"
#include "boot_state.hpp"
#include "csr.hpp"
#include "fault.hpp"
#include "irq_dispatch.hpp"
#include "page_map.hpp"
#include "plic.hpp"
#include "sbi.hpp"
#include "smp.hpp"
#include "timer.hpp"
#include "virt_layout.hpp"

extern "C" void kmain_entry(void* start_info);

extern "C" astia::i64 astia_syscall_dispatch(astia::u64 number, astia::u64 a0,
                                             astia::u64 a1, astia::u64 a2, astia::u64 a3,
                                             astia::u64 a4, astia::u64 a5,
                                             astia::arch::syscall_return* image);
extern "C" char       __trap_vector[];

namespace {
    using namespace astia::plat::riscv64_virt;
    using astia::arch::page_flags;
    using astia::arch::page_map;

    constexpr astia::u64 interrupt_bit = astia::u64{1} << 63;
    constexpr astia::u64 block_2m      = 0x200000;

    constexpr astia::u64 cause_supervisor_timer    = 5;
    constexpr astia::u64 cause_supervisor_external = 9;

    astia::u32 plic_context = astia::arch::riscv64::plic::context_for_hart(0);

    astia::hw::uart16550 console{uart_base};
    bool                 console_ready = false;

    astia::boot::boot_info* boot_info_storage = nullptr;

    void ensure_console() {
        if (console_ready)
            return;

        console.initialize(static_cast<astia::u32>(uart_clock));

        console_ready = true;
    }

    [[nodiscard]] bool fdt_at(astia::u64 address) {
        if (address == 0 || (address & 7u) != 0 || address < ram_base ||
            address >= ram_base + ram_window)
            return false;

        const auto*      bytes = reinterpret_cast<const astia::u8*>(address);
        const astia::u32 magic = (static_cast<astia::u32>(bytes[0]) << 24) |
                                 (static_cast<astia::u32>(bytes[1]) << 16) |
                                 (static_cast<astia::u32>(bytes[2]) << 8) |
                                 static_cast<astia::u32>(bytes[3]);

        return magic == 0xd00dfeedu;
    }

    [[nodiscard]] astia::u64 locate_dtb(astia::u64 hint) {
        if (fdt_at(hint))
            return hint;

        for (astia::u64 offset = 0; offset < 0x100000; offset += 8) {
            if (fdt_at(ram_base + offset))
                return ram_base + offset;
        }

        return 0;
    }

    [[nodiscard]] bool
    build_kernel_map(const astia::boot::riscv64::virt::boot_info& info) {
        page_map* map = astia::arch::kernel_page_map();

        *map = page_map::create(nullptr);

        if (!map->valid())
            return false;

        constexpr page_flags ram_flags =
            page_flags::present | page_flags::writable | page_flags::global;
        constexpr page_flags device_flags = page_flags::present | page_flags::writable |
                                            page_flags::device | page_flags::no_execute;

        for (astia::usz index = 0; index < info.memory_count; ++index) {
            const astia::u64 start = info.memory[index].base;
            const astia::u64 end   = start + info.memory[index].size;

            astia::u64 address = start;

            while (address < end && (address % block_2m) == 0 &&
                   end - address >= block_2m) {
                if (!map->map(address, address, block_2m / astia::mm::page_size,
                              ram_flags | astia::arch::page_flags::large))
                    return false;

                address += block_2m;
            }

            for (; address < end; address += 4096) {
                if (!map->map(address, address, 1, ram_flags))
                    return false;
            }
        }

        for (astia::u64 address = astia::plat::riscv64_virt::uart_base;
             address <
             astia::plat::riscv64_virt::uart_base + astia::plat::riscv64_virt::uart_size;
             address += 4096) {
            if (!map->map(address, address, 1, device_flags))
                return false;
        }

        // The PLIC window comes from the platform layer, not the DTB: the
        // parser only admits a matching node, and the map stays inside the
        // trusted range.
        const astia::u64 plic_start = plic_base & ~(block_2m - 1);
        const astia::u64 plic_end   = plic_base + plic_size;

        for (astia::u64 address = plic_start; address < plic_end; address += block_2m) {
            if (!map->map(address, address, block_2m / astia::mm::page_size,
                          device_flags | astia::arch::page_flags::large))
                return false;
        }

        console.write_line("page-map: activating");

        // PCIe ECAM: configuration space is plain device MMIO.
        for (astia::u64 address = astia::arch::riscv64::virt_layout::pci_ecam_base;
             address < astia::arch::riscv64::virt_layout::pci_ecam_base +
                           astia::arch::riscv64::virt_layout::pci_ecam_size;
             address += block_2m) {
            if (!map->map(address, address, block_2m / astia::mm::page_size,
                          device_flags | astia::arch::page_flags::large))
                return false;
        }

        // QEMU virt's PCI host bridge exposes BAR MMIO in this identity-mapped
        // window. Map it as device memory before probing PCI functions so the
        // direct PCI BAR mapper can safely borrow the addresses.
        for (astia::u64 address = astia::arch::riscv64::virt_layout::pci_mmio_base;
             address < astia::arch::riscv64::virt_layout::pci_mmio_base +
                           astia::arch::riscv64::virt_layout::pci_mmio_size;
             address += block_2m) {
            if (!map->map(address, address, block_2m / astia::mm::page_size,
                          device_flags | astia::arch::page_flags::large))
                return false;
        }

        map->activate();
        console.write_line("page-map: activated");

        return true;
    }

    void build_boot_info(const astia::boot::riscv64::virt::boot_info& info,
                         astia::u64                                   dtb_base) {
        static astia::boot::boot_info storage{};

        storage = astia::boot::boot_info{};

        // Firmware and the device tree live inside the RAM window, so the
        // map is emitted non-overlapping: reserved spans are carved out and
        // only the gaps become usable frames.
        const astia::u64 firmware_start = astia::plat::riscv64_virt::ram_base;
        const astia::u64 firmware_end   = firmware_start + 0x200000;
        const astia::u64 dtb_end        = dtb_base + info.dtb_size;

        for (astia::usz index = 0; index < info.memory_count; ++index) {
            const astia::u64 end = info.memory[index].base + info.memory[index].size;

            astia::u64 cursor = info.memory[index].base;

            const auto carve = [&](astia::u64 reserved_start, astia::u64 reserved_end) {
                if (reserved_end <= cursor || reserved_start >= end)
                    return;

                if (reserved_start > cursor)
                    storage.memory.try_add(cursor, reserved_start - cursor,
                                           astia::mm::memory_type::usable);

                const astia::u64 overlap_start =
                    reserved_start > cursor ? reserved_start : cursor;
                const astia::u64 overlap_end = reserved_end < end ? reserved_end : end;

                storage.memory.try_add(overlap_start, overlap_end - overlap_start,
                                       astia::mm::memory_type::reserved);

                if (overlap_end > cursor)
                    cursor = overlap_end;
            };

            carve(firmware_start, firmware_end);

            // The initrd is loader-owned data the frame allocator must never
            // hand out; carve the two spans in address order.
            const astia::u64 initrd_start = info.initrd_start;
            const astia::u64 initrd_end   = info.initrd_end;

            if (initrd_end > initrd_start && initrd_start < dtb_base) {
                carve(initrd_start, initrd_end);
                carve(dtb_base, dtb_end);
            }
            else {
                carve(dtb_base, dtb_end);

                if (initrd_end > initrd_start)
                    carve(initrd_start, initrd_end);
            }

            if (cursor < end)
                storage.memory.try_add(cursor, end - cursor,
                                       astia::mm::memory_type::usable);
        }

        if (info.initrd_end > info.initrd_start) {
            storage.initrd.paddr = info.initrd_start;
            storage.initrd.size  = info.initrd_end - info.initrd_start;
        }

        boot_info_storage = &storage;
    }

    [[noreturn]] void halt() {
        while (true) {
            astia::arch::riscv64::csr::wait_for_interrupt();
        }
    }
} // namespace

// Generic RISC-V entry: OpenSBI hands over in S-mode with a0 = hart id and
// a1 = DTB.  Build the kernel address space and boot info, then enter the
// generic kernel.
extern "C" [[noreturn]] void astia_riscv64_early_main(astia::u64 hart_id,
                                                      astia::u64 dtb_hint) {
    plic_context =
        astia::arch::riscv64::plic::context_for_hart(static_cast<astia::u32>(hart_id));

    ensure_console();
    console.write_line("ASTIA RISCV GENERIC BOOT: EARLY STAGE");

    const astia::u64 dtb_base = locate_dtb(dtb_hint);
    if (dtb_base == 0) {
        console.write_line("fdt: not found");
        halt();
    }

    astia::boot::riscv64::virt::boot_info info{};

    const astia::boot::riscv64::fdt::error parse_error = astia::boot::riscv64::fdt::parse(
        reinterpret_cast<const astia::u8*>(dtb_base), 0x100000,
        astia::boot::riscv64::fdt::console_policy{
            astia::plat::riscv64_virt::uart_base,
            static_cast<astia::u32>(astia::plat::riscv64_virt::uart_size)},
        astia::boot::riscv64::fdt::plic_policy{
            astia::plat::riscv64_virt::plic_base,
            static_cast<astia::u32>(astia::plat::riscv64_virt::plic_size)},
        info);

    if (parse_error != astia::boot::riscv64::fdt::error::none) {
        console.write("fdt: error=");
        console.write_line(astia::boot::riscv64::fdt::describe(parse_error));
        halt();
    }

    console.write_line("fdt: parsed");

    astia::arch::set_boot_entropy_seed(info.boot_entropy_seed, info.boot_entropy_words);

    astia::arch::riscv64::csr::write_stvec(reinterpret_cast<astia::u64>(&__trap_vector));

    if (!build_kernel_map(info)) {
        console.write_line("page-map: error");
        halt();
    }

    astia::arch::riscv64::smp::configure(info.hart_ids, info.hart_count,
                                         static_cast<astia::u32>(hart_id));

    console.write_line("ASTIA RISCV GENERIC BOOT: SV39 ON");
    console.write("page-map: satp=0x");
    console.write_hex(astia::arch::riscv64::csr::read_satp(), 16);
    console.write_line("");

    astia::arch::riscv64::plic::initialize(info.plic.base, plic_context);
    astia::arch::riscv64::configure_plic_irq_context(info.plic.base, plic_context);
    astia::arch::riscv64::install_pci_intx(info.pci_intx, info.plic.base, plic_context);

    const astia::u32 frequency =
        info.timebase_frequency != 0 ? info.timebase_frequency : 10000000;

    astia::arch::riscv64::timer::set_frequency(frequency);
    astia::arch::riscv64::timer::set_interval(frequency / 100);
    astia::arch::riscv64::csr::set_sie(
        astia::arch::riscv64::timer::supervisor_timer_interrupt |
        astia::arch::riscv64::plic::supervisor_external_interrupt);

    console.write_line("ASTIA RISCV GENERIC BOOT: TIMER READY");

    build_boot_info(info, dtb_base);

    astia::hw::pci_reset_bar_windows();

    const astia::hw::pci_bar_window pci_bar_window{
        astia::arch::riscv64::virt_layout::pci_mmio_base,
        astia::arch::riscv64::virt_layout::pci_mmio_base +
            astia::arch::riscv64::virt_layout::pci_mmio_size,
        false};

    (void) astia::hw::pci_add_bar_window(pci_bar_window);
    (void) astia::hw::pci_set_mmio_mapper(astia::arch::pci_mmio_map,
                                          astia::arch::pci_mmio_unmap);

    kmain_entry(nullptr);
    halt();
}

namespace astia::boot::riscv64::virt {
    void publish_boot_info(astia::boot::boot_info* info) {
        boot_info_storage = info;
    }

    astia::boot::boot_info* published_boot_info() {
        return boot_info_storage;
    }
} // namespace astia::boot::riscv64::virt

// S-mode trap dispatcher installed through stvec by the generic boot path.
extern "C" void riscv64_trap_dispatch(astia::u64 cause, astia::u64 epc, astia::u64 tval,
                                      astia::u64* frame) {
    (void) frame;

    if ((cause & interrupt_bit) != 0) {
        const astia::u64 code = cause & ~interrupt_bit;
        if (code == cause_supervisor_timer) {
            astia::arch::cpu::interrupt_enter();
            astia::arch::timer_dispatch();
            astia::arch::cpu::interrupt_exit();

            return;
        }

        if (code == cause_supervisor_external) {
            astia::arch::cpu::interrupt_enter();

            const astia::u32 irq = astia::arch::riscv64::plic::claim(
                astia::plat::riscv64_virt::plic_base, plic_context);
            if (irq != 0) {
                astia::arch::riscv64::dispatch_irq(irq);
                astia::arch::riscv64::plic::complete(astia::plat::riscv64_virt::plic_base,
                                                     plic_context, irq);
            }

            astia::arch::cpu::interrupt_exit();

            return;
        }
    }

    // Environment call from U-mode: the generic syscall door.
    if (cause == 8) {
        astia::arch::syscall_return image{};

        astia::arch::riscv64_syscall_capture(image, frame);

        const astia::i64 result =
            astia_syscall_dispatch(frame[17], frame[10], frame[11], frame[12], frame[13],
                                   frame[14], frame[15], &image);

        astia::arch::riscv64_syscall_return(image, frame, result);

        return;
    }

    // U-mode page faults: let the process layer grow the stack or resolve
    // copy-on-write, then fall back to signal delivery.  sstatus.SPP (bit 8)
    // in the frame tells whether the fault came from user mode.
    if ((cause & interrupt_bit) == 0 && cause >= 12 && cause <= 15 &&
        (frame[33] & 0x100) == 0) {
        if (astia::arch::riscv64::handle_user_fault(cause, tval, frame))
            return;
    }

    ensure_console();
    console.write("exception: cause=0x");
    console.write_hex(cause, 16);
    console.write(" epc=0x");
    console.write_hex(epc, 16);
    console.write(" tval=0x");
    console.write_hex(tval, 16);
    console.write(" ra=0x");
    console.write_hex(frame != nullptr ? frame[1] : 0, 16);
    console.write(" sstatus=0x");
    console.write_hex(astia::arch::riscv64::csr::read_sstatus(), 16);
    console.write(" satp=0x");
    console.write_hex(astia::arch::riscv64::csr::read_satp(), 16);
    console.write(" kroot=0x");
    console.write_hex(astia::arch::kernel_page_map()->root(), 16);
    console.write(" ecam=0x");
    console.write_hex(astia::arch::kernel_page_map()->translate(0x30000000), 16);
    console.write_line("");
    console.write_line("ASTIA RISCV VIRT BOOT: EXCEPTION HALT");

    astia::arch::riscv64::sbi::shutdown();
}
