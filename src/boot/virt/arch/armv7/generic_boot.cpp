#include "generic_boot.hpp"

#include <astia/arch/armv7/entropy.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/boot/armv7/fdt.hpp>
#include <astia/common.hpp>
#include <astia/dev/tty_input.hpp>
#include <astia/memory.hpp>

#include "../../arch/armv7/module_layout.hpp"
#include "../../dev/console.hpp"
#include "board.hpp"
#include "cpu.hpp"
#include "gicv2.hpp"
#include "mmu.hpp"
#include "pl011.hpp"
#include "timer.hpp"
#include "timer_source.hpp"

extern "C" char __vector_table[];
extern "C" char __image_start[];
extern "C" char __image_end[];

extern "C" void kmain_entry(void* start_info);

namespace {
    using namespace astia::plat::armv7_virt;

    constexpr astia::u32 pl011_tx_full   = 1u << 5;
    constexpr astia::u32 pl011_fr_offset = 0x18;
    // Bound one IRQ's FIFO drain so a stuck RXFE bit cannot wedge the
    // handler; the PL011 FIFO holds 16 bytes, the margin covers refills.
    constexpr astia::u32 receive_drain_limit = 64;

    class pl011_console_backend final : public astia::dev::console_backend {
        public:
        void set_base(astia::u64 base) {
            base_ = base;
        }

        bool write_byte(astia::u8 byte) override {
            auto* data = reinterpret_cast<volatile astia::u32*>(base_);
            auto* status =
                reinterpret_cast<volatile astia::u32*>(base_ + pl011_fr_offset);

            for (astia::u32 spin = 0; spin < 1000000; ++spin) {
                if ((*status & pl011_tx_full) == 0)
                    break;
            }

            *data = byte;

            return true;
        }

        /// Drain the receive FIFO into the virtual terminal input path and
        /// drop the level-sensitive interrupt sources afterwards.
        void handle_interrupt() {
            if (base_ == 0)
                return;

            const pl011_uart uart{base_};
            const astia::u32 status = uart.interrupt_status();

            if ((status & pl011_uart::receive_interrupt_bits) == 0)
                return;

            for (astia::u32 drained = 0;
                 drained < receive_drain_limit && !uart.receive_empty(); ++drained) {
                if (!astia::dev::tty_input_write(uart.read_byte())) {
                    // The tty ring is full and dropped the byte.  Mask the
                    // receive sources so the level line stops asserting.
                    //
                    // Order matters on SMP: a reader can drain the ring and
                    // run input_space() (which re-enables RX) between the
                    // failed write and this mask.  If the mask landed after
                    // that re-arm, nothing would enable RX again.  Masking
                    // first closes that window: the re-check below either
                    // sees the freed space and re-arms now, or leaves RX
                    // masked and the reader's later input_space() does it.
                    uart.disable_receive_interrupt();

                    if (astia::dev::tty_input_has_space())
                        uart.enable_receive_interrupt();

                    break;
                }
            }

            uart.clear_interrupts(pl011_uart::receive_interrupt_bits);
        }

        bool enable_receive() {
            if (base_ == 0)
                return false;

            pl011_uart{base_}.enable_receive_interrupt();

            return true;
        }

        /// A tty read freed ring space: re-arm the receive sources masked
        /// while the ring was full.
        void input_space() override {
            if (base_ != 0)
                pl011_uart{base_}.enable_receive_interrupt();
        }

        private:
        astia::u64 base_ = 0;
    };

    pl011_console_backend console_backend{};

    /// True only when the hint points into RAM and the FDT magic is there.
    bool fdt_at(astia::u64 address) {
        if (address == 0 || (address & 7u) != 0 || address < ram_base ||
            address >= ram_base + ram_window)
            return false;

        const auto* bytes = reinterpret_cast<const astia::u8*>(address);

        const astia::u64 magic = (static_cast<astia::u64>(bytes[0]) << 24) |
                                 (static_cast<astia::u64>(bytes[1]) << 16) |
                                 (static_cast<astia::u64>(bytes[2]) << 8) |
                                 static_cast<astia::u64>(bytes[3]);

        return magic == 0xd00dfeedull;
    }
} // namespace

namespace astia::boot::armv7::virt {
    namespace {
        struct boot_state {
            boot_info              parsed{};
            astia::boot::boot_info generic{};
        };

        boot_state& state() {
            static boot_state value{};

            return value;
        }
    } // namespace

    const boot_info& platform_info() {
        return state().parsed;
    }

    const astia::boot::boot_info& generic_info() {
        return state().generic;
    }

    astia::dev::console_backend* serial_console_backend() {
        return &console_backend;
    }

    bool serial_console_enable_receive() {
        return console_backend.enable_receive();
    }

    void serial_console_irq() {
        console_backend.handle_interrupt();
    }

    void publish_handoff(const boot_info& parsed, astia::u64 dtb_base) {
        boot_state& st = state();

        st.parsed  = parsed;
        st.generic = {};

        for (astia::usz index = 0; index < parsed.memory_count; ++index) {
            (void) st.generic.memory.try_add(parsed.memory[index].base,
                                             parsed.memory[index].size,
                                             astia::mm::memory_type::usable);
        }

        // The image and the loader's device tree live in RAM but are not the
        // frame allocator's to hand out.
        const astia::u64 image_start = astia::align_down(
            static_cast<astia::u64>(reinterpret_cast<astia::usz>(__image_start)),
            astia::mm::page_size);
        const astia::u64 image_end = astia::align_up(
            static_cast<astia::u64>(reinterpret_cast<astia::usz>(__image_end)),
            astia::mm::page_size);

        (void) st.generic.memory.try_add(image_start, image_end - image_start,
                                         astia::mm::memory_type::reserved);

        // Module images execute from a window within ARM branch range of the
        // kernel text; nothing else may own those frames.
        (void) st.generic.memory.try_add(astia::arch::armv7::module_window_base,
                                         astia::arch::armv7::module_window_size,
                                         astia::mm::memory_type::reserved);

        if (parsed.dtb_size != 0) {
            (void) st.generic.memory.try_add(dtb_base, parsed.dtb_size,
                                             astia::mm::memory_type::reserved);

            st.generic.boot_data.paddr = dtb_base;
            st.generic.boot_data.size  = parsed.dtb_size;
        }

        st.generic.cmdline = parsed.cmdline[0] == '\0' ? nullptr : parsed.cmdline;

        if (parsed.initrd.size != 0) {
            (void) st.generic.memory.try_add(parsed.initrd.base, parsed.initrd.size,
                                             astia::mm::memory_type::reserved);

            st.generic.initrd.paddr = parsed.initrd.base;
            st.generic.initrd.size  = parsed.initrd.size;
        }
    }
} // namespace astia::boot::armv7::virt

// Generic kernel entry for the ARMv7 port: prepare the boot environment the
// generic graph assumes, then hand over to kmain_entry.  The path grows
// toward the full init sequence; reaching kmain is the first milestone.
extern "C" [[noreturn]] void
astia_armv7_early_main(astia::u32 dtb_hint, astia::u32 machine_id, astia::u32 entry_r0) {
    (void) machine_id;
    (void) entry_r0;

    const astia::u64 dtb_base = fdt_at(dtb_hint) ? dtb_hint : ram_base;

    astia::boot::armv7::virt::boot_info info{};

    const astia::boot::armv7::fdt::error parse_error = astia::boot::armv7::fdt::parse(
        reinterpret_cast<const astia::u8*>(dtb_base), 0x100000,
        astia::boot::armv7::fdt::console_policy{pl011_base,
                                                static_cast<astia::u32>(pl011_size)},
        info);

    if (parse_error != astia::boot::armv7::fdt::error::none) {
        while (true) {
            astia::arch::armv7::cpu::halt();
        }
    }

    // Hand the loader seed and the RTC to the entropy source before any
    // userspace can ask for random bytes.
    astia::arch::armv7::install_boot_random_seed(info.rng_seed, info.rng_seed_length);

    if (info.rtc.base != 0)
        astia::arch::armv7::install_wall_clock(info.rtc.base);

    astia::boot::armv7::virt::publish_handoff(info, dtb_base);

    astia::plat::armv7_virt::pl011_uart console{info.console.base};

    console.initialize(static_cast<astia::u32>(pl011_clock));

    // Install the vector base before the MMU is enabled: with SCTLR.V
    // cleared, an exception between the enable and the VBAR write would
    // vector through whatever VBAR still held.
    astia::arch::armv7::cpu::install_vector_base(__vector_table);

    // Identity-map the device windows below RAM (GIC, PL011, PCIe) and the
    // RAM window above it.  The user address range below the first device
    // section stays unmapped and belongs to process address spaces.
    if (!astia::arch::armv7::mmu::map_device_range(
            static_cast<astia::u32>(astia::arch::user_layout_policy::kernel_window_base),
            static_cast<astia::u32>(ram_base)) ||
        !astia::arch::armv7::mmu::map_normal_range(
            static_cast<astia::u32>(ram_base),
            static_cast<astia::u32>(ram_base + ram_window))) {
        while (true) {
            astia::arch::armv7::cpu::halt();
        }
    }

    astia::arch::armv7::mmu::configure_direct_map(
        static_cast<astia::u32>(ram_base),
        static_cast<astia::u32>(ram_base + ram_window));

    if (!astia::arch::armv7::mmu::enable()) {
        while (true) {
            astia::arch::armv7::cpu::halt();
        }
    }

    // The MMU enable must not have disturbed the vector base.
    if (astia::arch::armv7::cpu::read_vector_base() !=
        reinterpret_cast<astia::u32>(__vector_table)) {
        while (true) {
            astia::arch::armv7::cpu::halt();
        }
    }

    if (!astia::arch::armv7::gicv2::initialize(
            static_cast<astia::u32>(info.gic_distributor.base),
            static_cast<astia::u32>(info.gic_cpu_interface.base))) {
        while (true) {
            astia::arch::armv7::cpu::halt();
        }
    }

    console_backend.set_base(info.console.base);
    (void) astia::dev::register_console("/dev/ttyS0", &console_backend);

    if (!astia::arch::armv7::timer::install_source(
            astia::plat::armv7_virt::timer_source()))
        console.write_line("timer: no platform timer source");

    console.write_line("ASTIA ARMV7 GENERIC: ENTERING KMAIN");

    kmain_entry(nullptr);

    while (true) {
        astia::arch::armv7::cpu::halt();
    }
}
