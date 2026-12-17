#include "generic_boot.hpp"

#include <astia/arch/user_layout.hpp>
#include <astia/boot.hpp>
#include <astia/common.hpp>
#include <astia/memory.hpp>

#include "../../arch/armv7/mmu.hpp"
#include "../../arch/armv7/module_layout.hpp"
#include "../../dev/console.hpp"
#include "board.hpp"
#include "cpu.hpp"
#include "sun4i_ccu.hpp"
#include "sun4i_intc.hpp"
#include "sun4i_timer.hpp"
#include "sun4i_uart.hpp"
#include "timer.hpp"

extern "C" char __vector_table[];
extern "C" char __image_start[];
extern "C" char __image_end[];

extern "C" void kmain_entry(void* start_info);

namespace {
    using namespace astia::plat::sun4i;

    class sun4i_console_backend final : public astia::dev::console_backend {
        public:
        void set_base(astia::u64 base) {
            uart_ = sun4i_uart{base};
        }

        bool write_byte(astia::u8 byte) override {
            return uart_.write_byte(byte);
        }

        private:
        sun4i_uart uart_{uart0_base};
    };

    sun4i_console_backend console_backend{};

    const char* handoff_name(astia::boot::armv7::sun4i::handoff_kind kind) {
        switch (kind) {
        case astia::boot::armv7::sun4i::handoff_kind::atags:
            return "atags";
        case astia::boot::armv7::sun4i::handoff_kind::fdt:
            return "fdt";
        case astia::boot::armv7::sun4i::handoff_kind::none:
            break;
        }

        return "none";
    }

    [[noreturn]] void halt() {
        while (true) {
            astia::arch::armv7::cpu::halt();
        }
    }
} // namespace

namespace astia::boot::armv7::sun4i {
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

    void publish_handoff(const boot_info& parsed, astia::u64 dtb_base) {
        boot_state& st = state();

        st.parsed  = parsed;
        st.generic = {};

        if (parsed.memory_count == 0)
            (void) st.generic.memory.try_add(astia::plat::sun4i::ram_base,
                                             astia::plat::sun4i::qemu_default_ram,
                                             astia::mm::memory_type::usable);

        for (u32 index = 0; index < parsed.memory_count; ++index) {
            (void) st.generic.memory.try_add(parsed.memory[index].base,
                                             parsed.memory[index].size,
                                             astia::mm::memory_type::usable);
        }

        // The image and the loader data live in RAM but are not the frame
        // allocator's to hand out.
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
} // namespace astia::boot::armv7::sun4i

// Generic kernel entry for the Allwinner A10 port: prepare the boot
// environment the generic graph assumes, then hand over to kmain_entry.
extern "C" [[noreturn]] void
astia_armv7_early_main(astia::u32 dtb_hint, astia::u32 machine_id, astia::u32 entry_r0) {
    (void) machine_id;
    (void) entry_r0;

    astia::plat::sun4i::sun4i_uart console{astia::plat::sun4i::uart0_base};

    astia::plat::sun4i::ccu::enable_uart0();

    console.initialize(astia::plat::sun4i::uart_clock_hz);

    // The Cortex-A8 has no ARM generic timer: hand the arch the A10 PIT
    // descriptor before anything reads a clock or initializes interrupts.
    (void) astia::arch::armv7::timer::install_source(astia::plat::sun4i::timer::source());

    astia::boot::armv7::sun4i::boot_info info{};

    astia::boot::armv7::sun4i::parse(dtb_hint, info);

    // u-boot hands ATAGS/DTB in r2, but a bare-metal loader may place the
    // DTB at the RAM base without setting r2; probe there as a fallback.
    if (info.kind == astia::boot::armv7::sun4i::handoff_kind::none)
        astia::boot::armv7::sun4i::parse(
            static_cast<astia::u32>(astia::plat::sun4i::ram_base), info);

    console.write_line("ASTIA SUN4I A10 BOOT: GENERIC STAGE");
    console.write("handoff: kind=");
    console.write(handoff_name(info.kind));
    console.write(" r2=0x");
    console.write_hex(dtb_hint, 8);
    console.write(" regions=0x");
    console.write_hex(info.memory_count, 8);
    console.write(" limit=0x");
    console.write_hex(info.ram_limit, 8);
    console.write_line("");

    astia::boot::armv7::sun4i::publish_handoff(info, dtb_hint);

    // Identity-map the A10 device window below RAM and the DRAM window above
    // it.  The user address range below the device window stays unmapped.
    if (!astia::arch::armv7::mmu::map_device_range(
            static_cast<astia::u32>(astia::plat::sun4i::device_window_base),
            static_cast<astia::u32>(astia::plat::sun4i::ram_base)) ||
        !astia::arch::armv7::mmu::map_normal_range(
            static_cast<astia::u32>(astia::plat::sun4i::ram_base),
            static_cast<astia::u32>(info.ram_limit)) ||
        !astia::arch::armv7::mmu::enable()) {
        console.write_line("mmu: error");
        halt();
    }

    console.write_line("ASTIA SUN4I A10 BOOT: MMU ON");
    console.write("mmu: sctlr=0x");
    console.write_hex(astia::arch::armv7::mmu::read_sctlr(), 8);
    console.write(" uart-lsr=0x");
    console.write_hex(console.read_flags(), 8);
    console.write_line("");

    astia::arch::armv7::cpu::install_vector_base(__vector_table);

    console.write("exception: vbar=0x");
    console.write_hex(reinterpret_cast<astia::u32>(__vector_table), 8);
    console.write_line("");

    astia::plat::sun4i::intc::initialize();

    console.write("intc: base=0x");
    console.write_hex(astia::plat::sun4i::intc_base, 8);
    console.write_line("");

    console_backend.set_base(astia::plat::sun4i::uart0_base);

    (void) astia::dev::register_console("/dev/ttyS0", &console_backend);

    console.write_line("ASTIA SUN4I A10 BOOT: ENTERING KMAIN");

    kmain_entry(nullptr);

    halt();
}
