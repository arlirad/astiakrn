// SPARC64 sun4u init steps for the generic kernel.
//
// The boot information is built by hand for now: QEMU sun4u has one RAM
// window and the loaded kernel image; the OpenBIOS device tree is not parsed
// yet.  Paging publishes the heap window on the TSB-backed kernel page map.

#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/boot.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/heap.hpp>

#include "../../dev/console.hpp"
#include "board.hpp"
#include "sabre_intx.hpp"
#include "timer.hpp"
#include "trap_state.hpp"

extern "C" char __image_end[];
extern "C" char trap_stack_guard[];

namespace astia::boot::sparc64::sun4u {
    astia::dev::console_backend* serial_console_backend();

    namespace {
        using namespace astia::plat::sparc64_sun4u;

        constexpr astia::u64 heap_base  = 0x48000000ull;
        constexpr astia::usz heap_bytes = 32 * 1024 * 1024;

        astia::boot::boot_info boot_information{};
        bool                   boot_information_ready = false;

        // Recursion deeper than the window file: a wrong spill/fill corrupts
        // the per-frame marker kept in a local register.
        [[gnu::noinline]] astia::u64 walk_windows(astia::u64 depth) {
            register astia::u64 marker asm("i3") = 0x1234 + depth;

            if (depth == 0)
                return marker;

            const astia::u64 inner = walk_windows(depth - 1);

            if (marker != 0x1234 + depth)
                return ~astia::u64{0};

            return inner;
        }

        bool heap_map(astia::u64 virt, astia::u64 phys) {
            return astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable |
                    astia::arch::page_flags::no_execute);
        }

        // QEMU sun4u exposes fw_cfg on ISA IO ports 0x510 (selector) and
        // 0x511 (data) of the ebus window; OpenBIOS publishes the initrd it
        // was given there, not in the device tree.  The selector is written
        // as a little-endian halfword (OpenBIOS out_le16): a big-endian
        // halfword store of the byte-swapped value.
        constexpr astia::u64 fw_cfg_selector_port = 0x1fe02000510ull;
        constexpr astia::u64 fw_cfg_data_port     = 0x1fe02000511ull;
        constexpr astia::u16 fw_cfg_initrd_addr   = 0x0a;
        constexpr astia::u16 fw_cfg_initrd_size   = 0x0b;

        astia::u32 fw_cfg_read_u32(astia::u16 selector) {
            const astia::u16 swapped =
                static_cast<astia::u16>((selector << 8) | (selector >> 8));

            __asm__ volatile("stha %0, [%1] 0x15"
                             :
                             : "r"(swapped), "r"(fw_cfg_selector_port)
                             : "memory");

            astia::u32 value = 0;

            for (astia::u32 i = 0; i < 4; ++i) {
                astia::u8 byte = 0;

                __asm__ volatile("lduba [%1] 0x15, %0"
                                 : "=r"(byte)
                                 : "r"(fw_cfg_data_port));

                value |= static_cast<astia::u32>(byte) << (i * 8);
            }

            return value;
        }

        /// QEMU exposes extra files through the fw_cfg file directory
        /// (selector 0x19): a big-endian count, then 64-byte entries of
        /// {size u32, select u16, reserved u16, name[56]}.  Stream the file
        /// named `opt/astia/initrd` into `destination`.
        bool fw_cfg_initrd_file(astia::u8* destination, astia::usz capacity,
                                astia::u64& copied) {
            constexpr astia::u16 file_directory = 0x19;

            const astia::u16 swapped =
                static_cast<astia::u16>((file_directory << 8) | (file_directory >> 8));

            __asm__ volatile("stha %0, [%1] 0x15"
                             :
                             : "r"(swapped), "r"(fw_cfg_selector_port)
                             : "memory");

            auto read_byte = []() {
                astia::u8 byte = 0;

                __asm__ volatile("lduba [%1] 0x15, %0"
                                 : "=r"(byte)
                                 : "r"(fw_cfg_data_port)
                                 : "memory");

                return byte;
            };

            astia::u32 count = 0;

            for (astia::u32 i = 0; i < 4; ++i) {
                count = (count << 8) | read_byte();
            }

            constexpr const char* wanted = "opt/astia/initrd";
            astia::u16            select = 0;
            astia::u32            size   = 0;

            for (astia::u32 entry = 0; entry < count; ++entry) {
                astia::u32 entry_size = 0;

                for (astia::u32 i = 0; i < 4; ++i) {
                    entry_size = (entry_size << 8) | read_byte();
                }

                astia::u16 entry_select = 0;

                for (astia::u32 i = 0; i < 2; ++i) {
                    entry_select =
                        static_cast<astia::u16>((entry_select << 8) | read_byte());
                }

                (void) read_byte();
                (void) read_byte();

                char name[57]{};

                for (astia::u32 i = 0; i < 56; ++i) {
                    name[i] = static_cast<char>(read_byte());
                }

                bool matches = true;

                for (astia::u32 i = 0; wanted[i] != '\0' || name[i] != '\0'; ++i) {
                    if (wanted[i] != name[i]) {
                        matches = false;

                        break;
                    }
                }

                if (matches) {
                    select = entry_select;
                    size   = entry_size;
                }
            }

            if (select == 0 || size == 0 || size > capacity)
                return false;

            const astia::u16 file_swapped =
                static_cast<astia::u16>((select << 8) | (select >> 8));

            __asm__ volatile("stha %0, [%1] 0x15"
                             :
                             : "r"(file_swapped), "r"(fw_cfg_selector_port)
                             : "memory");

            for (astia::u32 i = 0; i < size; ++i) {
                destination[i] = read_byte();
            }

            copied = size;

            return true;
        }

        // QEMU -fw_cfg delivered initrd: streamed into reserved low RAM
        // (16 MiB at 0x07000000) through the direct map, not a static
        // buffer - the SSH image is ~14 MiB.
        constexpr astia::u64 initrd_file_base     = 0x07000000ull;
        constexpr astia::u64 initrd_file_capacity = 0x01000000ull;
    } // namespace

    astia::core::task<void> step_boot(astia::init::context& ctx) {
        if (!boot_information_ready) {
            // QEMU sun4u: 128 MiB of RAM at address zero.  The map must be
            // disjoint (the frame allocator walks usable regions only and
            // does not subtract overlapping reserved ones), so the loaded
            // image splits the RAM window.
            const astia::u64 image_size =
                reinterpret_cast<astia::u64>(__image_end) - kernel_virtual_base;
            const astia::u64 image_end = 0x400000 + image_size;

            boot_information.memory.add(ram_base, 0x400000,
                                        astia::mm::memory_type::usable);
            // The loaded image (entry, trap table, TSB, stacks) is live.
            boot_information.memory.add(0x400000, image_size,
                                        astia::mm::memory_type::reserved);

            // The initrd can arrive two ways.  OpenBIOS publishes one via
            // fw_cfg entries 0x0a/0x0b, but that address is a firmware
            // address, not a physical one (see docs/sparc64-sun4u-boot.md).
            // A named fw_cfg file (QEMU -fw_cfg name=opt/astia/initrd,...)
            // is streamed by this kernel into a static buffer, which is a
            // real physical range the initrd step can mount.
            astia::u64 copied_initrd = 0;

            auto* const initrd_target =
                reinterpret_cast<astia::u8*>(astia::arch::kernel_base + initrd_file_base);

            if (fw_cfg_initrd_file(initrd_target, initrd_file_capacity, copied_initrd)) {
                boot_information.initrd.paddr = initrd_file_base;
                boot_information.initrd.size  = copied_initrd;
            }
            else {
                const astia::u32 initrd_size = fw_cfg_read_u32(fw_cfg_initrd_size);
                if (initrd_size != 0) {
                    boot_information.initrd.paddr = fw_cfg_read_u32(fw_cfg_initrd_addr);
                    boot_information.initrd.size  = initrd_size;
                }
            }

            // The streamed initrd is live firmware data: keep it out of the
            // frame allocator.
            if (boot_information.initrd.paddr == initrd_file_base &&
                boot_information.initrd.size <= initrd_file_capacity) {
                const astia::u64 size = boot_information.initrd.size;

                boot_information.memory.add(image_end, initrd_file_base - image_end,
                                            astia::mm::memory_type::usable);
                boot_information.memory.add(initrd_file_base, size,
                                            astia::mm::memory_type::reserved);
                boot_information.memory.add(initrd_file_base + size,
                                            ram_window - (initrd_file_base + size),
                                            astia::mm::memory_type::usable);
            }
            else {
                boot_information.memory.add(image_end, ram_window - image_end,
                                            astia::mm::memory_type::usable);
            }

            boot_information_ready = true;
        }

        ctx.info = &boot_information;

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_paging(astia::init::context&) {
        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map);

        // Unmap the page between the frame storage and the trap stack: an
        // overflow then faults into a nested trap instead of corrupting the
        // frame storage silently.  The early boot image mapping was installed
        // directly into the TSB, so adopt the page into the page map first
        // and then drop it.
        auto* const      map   = astia::arch::kernel_page_map();
        const auto       guard = reinterpret_cast<astia::vaddr_t>(trap_stack_guard);
        const astia::u64 delta = kernel_virtual_base - 0x400000;

        if (!map->map_4k(guard, guard - delta,
                         astia::arch::page_flags::present |
                             astia::arch::page_flags::writable) ||
            !map->unmap(guard))
            co_return astia::error_t::eio;

        const astia::u64 canary = walk_windows(20);

        astia::log::context<"boot">::info(
            "window canary=%llx spills=%llu fills=%llu",
            static_cast<unsigned long long>(canary),
            static_cast<unsigned long long>(window_spill_count),
            static_cast<unsigned long long>(window_fill_count));
        astia::log::flush();

        if (canary != 0x1234)
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_interrupts(astia::init::context&) {
        // The %tick handler is installed by the early bring-up; the generic
        // tick service is wired when the timer hook is consumed.  The Sabre
        // INTx backend must exist before PCI enumeration binds drivers, so
        // their IRQ claims resolve to a real line instead of the polled
        // fallback.
        astia::arch::sparc64::install_sabre_intx();

        // Arm the %tick compare.  Only the bring-up image used to do this, so
        // in the generic kernel the tick never fired: the clock stayed at
        // zero (every log line read 0.000000), the scheduler tick was never
        // driven, and the entropy pool got no strong word - a blocking
        // getrandom then spins forever (sshd hung before it could start).
        astia::arch::sparc64::timer::set_pil(0);
        astia::arch::sparc64::timer::set_interval(astia::plat::sparc64_sun4u::tick_hz /
                                                  100);
        astia::arch::sparc64::timer::arm();
        astia::arch::sparc64::timer::enable_interrupts();

        // PCI BAR mapping needs the arch mapper: without it no driver can
        // own its device's MMIO window.
        if (!astia::hw::pci_set_mmio_mapper(astia::arch::pci_mmio_map,
                                            astia::arch::pci_mmio_unmap))
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_smp(astia::init::context&) {
        // Single CPU: secondary bring-up is not implemented.
        co_return astia::error_t::enone;
    }

    // Publish the port's serial line as /dev/console so process standard
    // streams have a character device (the generic 16550 tty is inert here).
    astia::core::task<void> step_console(astia::init::context&) {
        if (!astia::dev::serial_console_init(serial_console_backend()))
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }
} // namespace astia::boot::sparc64::sun4u

ASTIA_INIT_STEP(early, boot_info, astia::boot::sparc64::sun4u::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::sparc64::sun4u::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::sparc64::sun4u::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::sparc64::sun4u::step_smp, "boot_info",
                "interrupts")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::sparc64::sun4u::step_console,
                "virtual_tty")
