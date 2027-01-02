#include <astia/arch/cpu.hpp>
#include <astia/arch/page_flags.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/boot.hpp>
#include <astia/boot/riscv32/fdt.hpp>
#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>
#include <astia/mm/memory_map.hpp>

#include "board.hpp"
#include "boot_state.hpp"
#include "csr.hpp"
#include "fault.hpp"
#include "plic.hpp"
#include "sbi.hpp"
#include "timer.hpp"

extern "C" void kmain_entry(void* start_info);

namespace astia::proc {
    /// src/proc/proc.cpp: exits the current thread once a fatal signal or a
    /// process exit marked it.  Weak: the bring-up image links this boot
    /// library without the process layer.
    void terminate_current_if_killed() __attribute__((weak));
} // namespace astia::proc

namespace {
    /// Exception-return boundary: a fatal delivery only marks the thread for
    /// kill, so the exit has to happen before sret resumes the faulting
    /// instruction.
    void terminate_if_killed() {
        if (astia::proc::terminate_current_if_killed != nullptr)
            astia::proc::terminate_current_if_killed();
    }
} // namespace
extern "C" char __trap_vector[];

namespace astia::arch::riscv32 {
    /// Hands the FDT /chosen/rng-seed to the entropy pool (port.cpp).
    void install_boot_random_seed(const astia::u8* bytes, astia::usz length);

    /// Publishes the ECAM window the boot stage mapped (port.cpp).
    void set_pci_ecam(astia::u64 base, astia::u64 size, astia::u8 bus_first,
                      astia::u8 bus_last);

    /// Publishes the PCIe MMIO window BARs are assigned in (port.cpp).
    void set_pci_mmio_window(astia::u64 base, astia::u64 size);
} // namespace astia::arch::riscv32

extern "C" astia::i64 astia_syscall_dispatch(astia::u64 number, astia::u64 a0,
                                             astia::u64 a1, astia::u64 a2, astia::u64 a3,
                                             astia::u64 a4, astia::u64 a5,
                                             astia::arch::syscall_return* image);

namespace {
    using namespace astia::plat::riscv32_virt;
    using astia::arch::page_flags;
    using astia::arch::page_map;

    constexpr astia::u32 interrupt_bit = astia::u32{1} << 31;
    constexpr astia::u64 block_2m      = 0x200000;

    constexpr astia::u32 cause_supervisor_timer    = 5;
    constexpr astia::u32 cause_supervisor_external = 9;

    constexpr astia::u32 plic_context = 1;

    // Firmware (OpenSBI) owns the first 2 MiB of RAM; the kernel is linked
    // right after it.
    constexpr astia::u64 firmware_size = 0x200000;

    astia::hw::uart16550 console{uart_base};
    bool                 console_ready = false;

    astia::boot::boot_info* boot_info_storage = nullptr;

    void ensure_console() {
        if (console_ready)
            return;

        console.initialize(astia::u32{uart_clock});

        console_ready = true;
    }

    [[nodiscard]] bool fdt_at(astia::u64 address) {
        if (address == 0 || (address & 7u) != 0 || address < ram_base ||
            address >= static_cast<astia::u64>(ram_base) + ram_window)
            return false;

        const auto* bytes =
            reinterpret_cast<const astia::u8*>(static_cast<astia::usz>(address));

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
            if (fdt_at(static_cast<astia::u64>(ram_base) + offset))
                return static_cast<astia::u64>(ram_base) + offset;
        }

        return 0;
    }

    /// Identity-map one physical range of `bytes`, preferring 4 MiB megapages
    /// through the shared 2 MiB entry point when both ends allow it.
    [[nodiscard]] bool map_range(page_map* map, astia::u64 start, astia::u64 bytes,
                                 page_flags flags) {
        if (bytes == 0)
            return true;

        const astia::u64 end = start + bytes;

        astia::u64 address = start;

        while (address < end && (address % block_2m) != 0 && end - address >= 4096) {
            if (!map->map(address, address, 1, flags))
                return false;

            address += 4096;
        }

        while (address < end && end - address >= block_2m) {
            if (!map->map(address, address, block_2m / astia::mm::page_size,
                          flags | astia::arch::page_flags::large))
                return false;

            address += block_2m;
        }

        while (address < end) {
            if (!map->map(address, address, 1, flags))
                return false;

            address += 4096;
        }

        return true;
    }

    [[nodiscard]] bool
    build_kernel_map(const astia::boot::riscv32::virt::boot_info& info) {
        page_map* map = astia::arch::kernel_page_map();

        *map = page_map::create(nullptr);

        if (!map->valid())
            return false;

        constexpr page_flags ram_flags =
            page_flags::present | page_flags::writable | page_flags::global;
        constexpr page_flags device_flags = page_flags::present | page_flags::writable |
                                            page_flags::device | page_flags::no_execute;

        for (astia::usz index = 0; index < info.memory_count; ++index) {
            if (!map_range(map, info.memory[index].base, info.memory[index].size,
                           ram_flags))
                return false;
        }

        if (!map_range(map, uart_base, uart_size, device_flags))
            return false;

        if (!map_range(map, info.plic.base, info.plic.size, device_flags))
            return false;

        // PCIe ECAM (bus 0).  Kernel-only, eagerly mapped before any child
        // address space exists, so the cloned low half has it.
        if (!map_range(map, ecam_base, ecam_bus_bytes, device_flags))
            return false;

        console.write_line("page-map: activating");
        map->activate();
        console.write_line("page-map: activated");

        return true;
    }

    void build_boot_info(const astia::boot::riscv32::virt::boot_info& info,
                         astia::u64                                   dtb_base) {
        static astia::boot::boot_info storage{};

        storage = astia::boot::boot_info{};

        // Firmware and the device tree live inside the RAM window, so the
        // map is emitted non-overlapping: reserved spans are carved out and
        // only the gaps become usable frames.
        const astia::u64 firmware_start = ram_base;
        const astia::u64 firmware_end   = firmware_start + firmware_size;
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
            carve(dtb_base, dtb_end);

            if (info.initrd_end > info.initrd_start)
                carve(info.initrd_start, info.initrd_end);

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
            astia::arch::riscv32::csr::wait_for_interrupt();
        }
    }
} // namespace

// Generic RISC-V 32-bit entry: OpenSBI hands over in S-mode with a0 = hart id
// and a1 = DTB.  Build the kernel address space and boot info, then enter the
// generic kernel.
extern "C" [[noreturn]] void astia_riscv32_early_main(astia::u32 hart_id,
                                                      astia::u32 dtb_hint) {
    ensure_console();
    console.write_line("ASTIA RISCV32 GENERIC BOOT: EARLY STAGE");

    const astia::u64 dtb_base = locate_dtb(dtb_hint);
    if (dtb_base == 0) {
        console.write_line("fdt: not found");
        halt();
    }

    astia::boot::riscv32::virt::boot_info info{};

    const astia::boot::riscv32::fdt::error parse_error = astia::boot::riscv32::fdt::parse(
        reinterpret_cast<const astia::u8*>(static_cast<astia::usz>(dtb_base)), 0x100000,
        astia::boot::riscv32::fdt::console_policy{uart_base,
                                                  static_cast<astia::u32>(uart_size)},
        astia::boot::riscv32::fdt::plic_policy{plic_base,
                                               static_cast<astia::u32>(plic_size)},
        info);

    if (parse_error != astia::boot::riscv32::fdt::error::none) {
        console.write("fdt: error=");
        console.write_line(astia::boot::riscv32::fdt::describe(parse_error));
        halt();
    }

    console.write_line("fdt: parsed");

    astia::arch::riscv32::install_boot_random_seed(info.rng_seed, info.rng_seed_length);

    // The seed now belongs to the port: do not keep a second copy in the
    // boot info.  The store goes through a volatile pointer so it cannot be
    // dead-store eliminated.
    for (astia::u32 index = 0;
         index < info.rng_seed_length && index < sizeof(info.rng_seed); ++index) {
        static_cast<volatile astia::u8*>(info.rng_seed)[index] = 0;
    }

    info.rng_seed_length = 0;

    astia::arch::riscv32::csr::write_stvec(
        static_cast<astia::u32>(reinterpret_cast<astia::usz>(&__trap_vector)));

    if (!build_kernel_map(info)) {
        console.write_line("page-map: error");
        halt();
    }

    console.write_line("ASTIA RISCV32 GENERIC BOOT: SV32 ON");
    console.write("page-map: satp=0x");
    console.write_hex(astia::arch::riscv32::csr::read_satp(), 8);
    console.write_line("");

    astia::arch::riscv32::set_pci_ecam(ecam_base, ecam_bus_bytes, 0, 0);
    astia::arch::riscv32::set_pci_mmio_window(pci_mmio_base, pci_mmio_size);

    astia::arch::riscv32::plic::initialize(info.plic.base, plic_context);

    astia::arch::riscv32::plic::set_route(info.plic.base,
                                          astia::arch::platform::online_cpu_count());

    const astia::u32 frequency =
        info.timebase_frequency != 0 ? info.timebase_frequency : 10000000;

    astia::arch::riscv32::timer::set_frequency(frequency);
    astia::arch::riscv32::timer::set_interval(frequency / 100);
    astia::arch::riscv32::csr::set_sie(
        astia::arch::riscv32::timer::supervisor_timer_interrupt);

    console.write_line("ASTIA RISCV32 GENERIC BOOT: TIMER READY");

    build_boot_info(info, dtb_base);

    (void) hart_id;

    console.write_line("ASTIA RISCV32 GENERIC BOOT: KMAIN");
    kmain_entry(nullptr);
    halt();
}

namespace astia::boot::riscv32::virt {
    void publish_boot_info(astia::boot::boot_info* info) {
        boot_info_storage = info;
    }

    astia::boot::boot_info* published_boot_info() {
        return boot_info_storage;
    }
} // namespace astia::boot::riscv32::virt

// S-mode trap dispatcher installed through stvec by the generic boot path.
extern "C" void riscv32_trap_dispatch(astia::u32 cause, astia::u32 epc, astia::u32 tval,
                                      astia::u32* frame) {
    if ((cause & interrupt_bit) != 0) {
        const astia::u32 code = cause & ~interrupt_bit;
        if (code == cause_supervisor_timer) {
            astia::arch::cpu::interrupt_enter();
            astia::arch::timer_dispatch();
            astia::arch::cpu::interrupt_exit();

            return;
        }

        if (code == cause_supervisor_external) {
            astia::arch::cpu::interrupt_enter();

            const astia::u32 irq = astia::arch::riscv32::plic::claim(
                astia::plat::riscv32_virt::plic_base, plic_context);
            if (irq != 0)
                astia::arch::riscv32::plic::complete(astia::plat::riscv32_virt::plic_base,
                                                     plic_context, irq);

            astia::arch::cpu::interrupt_exit();

            return;
        }
    }

    // Environment call from U-mode: the generic syscall door.
    if (cause == 8) {
        astia::arch::syscall_return image{};

        astia::arch::riscv32_syscall_capture(image, frame);

        // Registers are 32 bits wide; sign-extend so negative arguments
        // (offsets, statuses, -1 pids) reach 64-bit handlers intact.
        const astia::i64 result = astia_syscall_dispatch(
            frame[17],
            static_cast<astia::u64>(astia::arch::sign_extend_argument(frame[10])),
            static_cast<astia::u64>(astia::arch::sign_extend_argument(frame[11])),
            static_cast<astia::u64>(astia::arch::sign_extend_argument(frame[12])),
            static_cast<astia::u64>(astia::arch::sign_extend_argument(frame[13])),
            static_cast<astia::u64>(astia::arch::sign_extend_argument(frame[14])),
            static_cast<astia::u64>(astia::arch::sign_extend_argument(frame[15])),
            &image);

        astia::arch::riscv32_syscall_return(image, frame, result);

        terminate_if_killed();

        return;
    }

    // U-mode page faults: let the process layer grow the stack or resolve
    // copy-on-write, then fall back to signal delivery.  sstatus.SPP (bit 8)
    // in the frame tells whether the fault came from user mode.
    // Every U-mode exception except the ecall above can become a signal:
    // a page fault carries stval as the address, the others report sepc so
    // an illegal instruction or breakpoint kills the process, not the
    // machine.
    const auto plan = astia::arch::riscv32::plan_user_trap(cause, frame[33]);

    if (plan.deliver) {
        const astia::u32 address = plan.address_is_stval ? tval : epc;

        if (astia::arch::riscv32::handle_user_fault(cause, address, frame)) {
            if (plan.terminate_after)
                terminate_if_killed();

            return;
        }
    }

    ensure_console();
    console.write("exception: cause=0x");
    console.write_hex(cause, 8);
    console.write(" epc=0x");
    console.write_hex(epc, 8);
    console.write(" tval=0x");
    console.write_hex(tval, 8);
    console.write(" sstatus=0x");
    console.write_hex(astia::arch::riscv32::csr::read_sstatus(), 8);
    console.write_line("");
    console.write_line("ASTIA RISCV32 VIRT BOOT: EXCEPTION HALT");

    astia::arch::riscv32::sbi::shutdown();
}
