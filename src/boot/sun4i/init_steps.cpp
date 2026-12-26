#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/fs.hpp>
#include <astia/hw/platform.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/memory.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/share.hpp>

#include "../../arch/armv7/mmu.hpp"
#include "../../dev/console.hpp"
#include "arch/armv7/axp209.hpp"
#include "arch/armv7/sun4i_ccu.hpp"
#include "arch/armv7/sun4i_intc.hpp"
#include "arch/armv7/sun4i_mmc.hpp"
#include "arch/armv7/sun4i_timer.hpp"
#include "arch/armv7/sun4i_usb.hpp"
#include "board.hpp"
#include "generic_boot.hpp"

// Platform steps of the generic init graph on the Allwinner A10: publish the
// boot handoff, install the kernel page map the heap is backed from, and arm
// the A10 timer through the INTC.
namespace astia::boot::armv7::sun4i::early {
    using namespace astia::plat::sun4i;

    namespace {
        /// Heap window: above the identity-mapped DRAM, so its 4 KiB pages get
        /// fresh level-2 tables instead of splitting mapped sections.
        astia::u64 heap_window() {
            constexpr astia::u64 window_alignment = 0x200000; // 2 MiB section

            return astia::align_up(platform_info().ram_limit, window_alignment);
        }

        /// Heap backing pages are kernel allocations: writable, never
        /// executed, mapped through the kernel page map.
        bool heap_map(astia::u64 virt, astia::u64 phys) {
            return astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable);
        }

        /// Platform tick: the A10 timer is the only periodic source on the
        /// Cortex-A8, so its handler owns the PIT status bit.
        void timer_interrupt() {
            astia::plat::sun4i::timer::clear_irq();
        }

        void copy_text(const char* source, char* destination, astia::usz capacity) {
            astia::usz index = 0;

            while (source[index] != '\0' && index + 1 < capacity) {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }

        void append_text(char* destination, astia::usz capacity, const char* text) {
            astia::usz length = 0;

            while (length < capacity && destination[length] != '\0') {
                ++length;
            }

            copy_text(text, destination + length, capacity - length);
        }

        /// Fixed board table for handoffs without a device tree (QEMU's
        /// cubieboard passes ATAGS).  The entries describe the same EHCI
        /// pairs the A10 device tree does, so the platform drivers bind
        /// identically on both paths.
        struct legacy_platform_device {
            const char* name;
            astia::u64  base;
            astia::u32  interrupt;
        };

        astia::core::task<void> publish_legacy_platform_devices() {
            constexpr legacy_platform_device table[] = {
                {"usb@1c14000", ehci0_base, ehci0_irq},
                {"usb@1c1c000", ehci1_base, ehci1_irq},
            };

            for (const legacy_platform_device& entry : table) {
                astia::hw::platform_device device{};

                copy_text("/soc/", device.path, sizeof device.path);
                append_text(device.path, sizeof device.path, entry.name);
                copy_text(entry.name, device.name, sizeof device.name);
                copy_text("allwinner,sun4i-a10-ehci", device.compatible,
                          sizeof device.compatible);

                device.ranges[0]     = {entry.base, 0x100};
                device.range_count   = 1;
                device.interrupt     = entry.interrupt;
                device.has_interrupt = true;

                (void) co_await astia::hw::platform_add(device);
            }

            co_return astia::error_t::enone;
        }
    } // namespace

    astia::core::task<void> step_boot(astia::init::context& ctx) {
        ctx.info = &generic_info();

        co_return astia::error_t::enone;
    }

    /// Adopt the early identity map into the kernel page map, activate it and
    /// publish the heap window.  From here on every generic mapping (heap,
    /// address spaces) goes through page_map.
    astia::core::task<void> step_paging(astia::init::context&) {
        astia::arch::page_map map = astia::arch::page_map::create();

        if (!map.valid())
            co_return astia::error_t::enomem;

        auto* root = reinterpret_cast<astia::u32*>(static_cast<astia::usz>(map.root()));
        const astia::u32* identity = astia::arch::armv7::mmu::identity_root();

        // Adopt the early identity map, but drop user access from the
        // kernel sections.  The A10 device window may start below the ARMv7
        // user-layout kernel window (sun4i overrides it to 0x01000000), so
        // sanitize from whichever is lower.
        constexpr astia::usz policy_window_slot =
            static_cast<astia::usz>(
                astia::arch::user_layout_policy::kernel_window_base) >>
            20;
        constexpr astia::usz device_window_slot = 0x01c00000u >> 20;
        constexpr astia::usz first_kernel_slot  = policy_window_slot < device_window_slot
                                                      ? policy_window_slot
                                                      : device_window_slot;

        for (astia::usz slot = 0; slot < 4096; ++slot) {
            astia::u32 entry = identity[slot];

            if (slot >= first_kernel_slot && (entry & 0x3u) == 0x2u) {
                // Section: AP[1:0]=01, AP[2]=0 -> privileged RW, user none.
                entry = (entry & ~(0x3u << 10)) | (0x1u << 10);
            }

            root[slot] = entry;
        }

        *astia::arch::kernel_page_map() = static_cast<astia::arch::page_map&&>(map);

        astia::arch::kernel_page_map()->activate();

        astia::mm::heap::configure(reinterpret_cast<void*>(heap_window()),
                                   astia::mm::heap::region_bytes, heap_map,
                                   astia::mm::heap::unmap_kernel_page);

        co_return astia::error_t::enone;
    }

    /// Arm Timer0 in the INTC and open the IRQ gate.
    astia::core::task<void> step_interrupts(astia::init::context&) {
        constexpr astia::u32 tick_hz = 100;

        constexpr astia::u32 interval = astia::plat::sun4i::timer_clock_hz / tick_hz;

        if (!astia::arch::register_irq_handler(
                static_cast<astia::u8>(astia::plat::sun4i::timer0_irq), timer_interrupt))
            co_return astia::error_t::eio;

        astia::plat::sun4i::timer::initialize(interval);
        astia::plat::sun4i::intc::enable(astia::plat::sun4i::timer0_irq);
        astia::plat::sun4i::timer::start();

        astia::arch::cpu::interrupts();

        co_return astia::error_t::enone;
    }

    /// Expose UART0 as the process console tty: registers `/dev/console`
    /// backed by the serial backend so standard streams can be opened.
    astia::core::task<void> step_console(astia::init::context&) {
        if (!astia::dev::serial_console_init(serial_console_backend()))
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }

    /// Power the USB PHY and open the host controller clocks/resets.  The USB
    /// driver module probes the EHCI controllers once userspace loads it.
    astia::core::task<void> step_usb_host(astia::init::context&) {
        astia::plat::sun4i::usb::initialize();

        co_return astia::error_t::enone;
    }

    namespace {
        astia::dev::blk::partition_set mmb0_partitions;

        struct publish_mmb0_partitions
            : astia::evt::handler<publish_mmb0_partitions,
                                  astia::dev::blk::blkdev_published> {
            static void handle(
            astia::dev::blk::blkdev& block, const char* name, astia::hw::owner_id owner) {
                if (name == nullptr || name[0] != 'm' || name[1] != 'm' ||
                    name[2] != 'b' || name[3] != '0' || name[4] != '\0')
                    return;

                (void) mmb0_partitions.publish(block, name, owner);
            }
        };

        /// The SD card as a block device: byte requests come in through the
        /// shared blkdev cache, whole blocks go to the SD host driver.
        class sd_block final : public astia::dev::blk::blkdev {
            public:
            explicit sd_block(sun4i_mmc& host)
                : blkdev("mmb0", 1, host.block_size()), host_(host) {}

            protected:
            long read_blocks(void* buffer, astia::u32 length,
                             astia::u64 offset) override {
                const astia::u32 block = host_.block_size();
                const astia::u32 count = length / block;

                if (!host_.read_blocks(static_cast<astia::u32>(offset / block), buffer,
                                       count))
                    return -EIO;

                return static_cast<long>(length);
            }

            long write_blocks(const void* buffer, astia::u32 length,
                              astia::u64 offset) override {
                const astia::u32 block = host_.block_size();
                const astia::u32 count = length / block;

                if (!host_.write_blocks(static_cast<astia::u32>(offset / block), buffer,
                                        count))
                    return -EIO;

                return static_cast<long>(length);
            }

            private:
            sun4i_mmc& host_;
        };
    } // namespace

    /// Probe SDC0: bring the controller up, identify the card, publish it as
    /// /dev/mmb0 and read its first sector through the block layer.
    /// QEMU's cubieboard models the SD host, so a -drive if=sd image is
    /// enough to exercise the whole stack.
    astia::core::task<void> step_mmc(astia::init::context& ctx) {
        using logs = astia::log::context<"sun4i">::child<"mmc">;

        // The block device (and its devfs node) live for the whole boot, so
        // the host outlives this step.
        static sun4i_mmc host{mmc0_base};
        static sd_block  block{host};

        static astia::dev::device_file file{&block};
        static astia::evt::subscription partition_handler =
            ctx.mediator.subscribe<publish_mmb0_partitions>();

        ccu::enable_mmc0(400000);

        if (!host.initialize()) {
            logs::error("controller init failed");

            co_return astia::error_t::eio;
        }

        if (!host.identify()) {
            logs::error("no card");

            co_return astia::error_t::enone;
        }

        logs::info("card sectors=%llu high_capacity=%u",
                   static_cast<unsigned long long>(host.sector_count()),
                   host.high_capacity() ? 1u : 0u);

        // Identification runs at the 400 kHz the card requires; data
        // transfers go at the full 24 MHz source rate.  Clock only - the
        // module reset must not be re-pulsed under a running controller.
        ccu::set_mmc0_clock(24000000);

        block.configure_geometry(host.sector_count() * host.block_size(),
                                 host.block_size());

        astia::fs::device_node_descriptor node{};

        node.name        = "mmb0";
        node.node        = astia::mm::shptr<astia::fs::file>::borrowed(&file);
        node.type        = astia::fs::file_type::block;
        node.permissions = astia::fs::default_block_device_permissions;
        node.capabilities =
            static_cast<astia::u32>(astia::fs::device_node_capability::readable);

        astia::fs::device_node_handle handle{};

        if (astia::fs::register_device_node(node, handle) < 0) {
            logs::error("node registration failed");

            co_return astia::error_t::eio;
        }

        if (!partition_handler) {
            logs::error("partition notification registration failed");
            co_return astia::error_t::eio;
        }

        ctx.mediator.notify<astia::dev::blk::blkdev_published>(
            block, "mmb0", astia::hw::kernel_owner);

        u32 sector[128]{};

        if (block.read(sector, sizeof sector, 0) != static_cast<long>(sizeof sector)) {
            logs::error("block read failed");

            co_return astia::error_t::eio;
        }

        logs::info("mmb0 sector0: %x %x %x %x", sector[0], sector[1], sector[2],
                   sector[3]);

        co_return astia::error_t::enone;
    }

    /// Report the AXP209 power state once the LCD console can display it.
    /// Read-only: this step changes no rail.
    astia::core::task<void> step_axp(astia::init::context&) {
        using logs = astia::log::context<"sun4i">::child<"axp">;

        const astia::plat::sun4i::axp209::state pmic =
            astia::plat::sun4i::axp209::probe();

        if (!pmic.valid) {
            logs::error("no response from the AXP209 at 0x34");

            co_return astia::error_t::enone;
        }

        logs::info(
            "id=%x status=%x out=%x ldo2=%x ldo3=%x ldo4=%x",
            static_cast<unsigned>(pmic.chip_id), static_cast<unsigned>(pmic.power_status),
            static_cast<unsigned>(pmic.output_control), static_cast<unsigned>(pmic.ldo2),
            static_cast<unsigned>(pmic.ldo3), static_cast<unsigned>(pmic.ldo4));
        logs::info(
            "gpio=%x %x %x %x %x %x", static_cast<unsigned>(pmic.gpio[0]),
            static_cast<unsigned>(pmic.gpio[1]), static_cast<unsigned>(pmic.gpio[2]),
            static_cast<unsigned>(pmic.gpio[3]), static_cast<unsigned>(pmic.gpio[4]),
            static_cast<unsigned>(pmic.gpio[5]));

        co_return astia::error_t::enone;
    }

    /// Publish the platform devices and bind their drivers.  Firmware (the
    /// device tree) is authoritative; the fixed board table stands in when the
    /// handoff carried none.  This runs in the late phase because a driver
    /// probe may suspend while it enumerates its bus.
    astia::core::task<void> step_platform(astia::init::context&) {
        const auto& info = platform_info();

        if (info.dtb_size != 0 && info.dtb_base != 0)
            (void) co_await astia::hw::platform_enumerate(
                reinterpret_cast<const astia::u8*>(
                    static_cast<astia::usz>(info.dtb_base)),
                info.dtb_size);
        else
            co_await publish_legacy_platform_devices();

        co_return astia::error_t::enone;
    }

    /// Single-core port: there is no secondary CPU to bring up, so the step
    /// only publishes the boot CPU's topology state.
    astia::core::task<void> step_smp(astia::init::context&) {
        astia::arch::cpu::note_online(0);

        co_return astia::error_t::enone;
    }
} // namespace astia::boot::armv7::sun4i::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::armv7::sun4i::early::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::armv7::sun4i::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::armv7::sun4i::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::armv7::sun4i::early::step_console,
                "fs", "interrupts")
ASTIA_INIT_STEP(devices, usb_host, astia::boot::armv7::sun4i::early::step_usb_host,
                "interrupts")
ASTIA_INIT_STEP(devices, mmc, astia::boot::armv7::sun4i::early::step_mmc, "interrupts")
ASTIA_INIT_STEP(devices, axp, astia::boot::armv7::sun4i::early::step_axp, "framebuffer")
ASTIA_INIT_STEP(late, platform, astia::boot::armv7::sun4i::early::step_platform, "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::armv7::sun4i::early::step_smp, "boot_info",
                "interrupts")
