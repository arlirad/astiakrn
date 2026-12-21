#include "early_boot.hpp"

#include <astia/arch/page_map.hpp>

#include "../../dev/console.hpp"
#include "arch/sparc/timer.hpp"
#include "board.hpp"
#include "boot_handoff.hpp"
#include "console.hpp"
#include "handoff.hpp"
#include "mmu.hpp"

namespace astia::boot::sparc::sun4m::early {
    namespace {
        namespace platform = astia::plat::sparc_sun4m;

        struct state {
            astia::boot::sparc::sun4m::boot_info parsed;
            astia::boot::boot_info               generic;
        };

        state& boot_state() {
            static state value{};

            return value;
        }

        u32 fw_cfg_read_u32(u16 selector) {
            constexpr u32 selector_port = 0x00000510;
            constexpr u32 data_port     = selector_port + 2;
            u32           value         = 0;

            __asm__ volatile("stha %0, [%1] 0x2d"
                             :
                             : "r"(selector), "r"(selector_port)
                             : "memory");

            for (u32 index = 0; index < 4; ++index) {
                u32 byte = 0;

                __asm__ volatile("lduba [%1] 0x2d, %0"
                                 : "=r"(byte)
                                 : "r"(data_port)
                                 : "memory");

                value |= (byte & 0xffu) << (index * 8);
            }

            return value;
        }

        void read_initrd_handoff(astia::boot::sparc::sun4m::boot_info& info) {
            // QEMU's sun4m fw_cfg selectors are FW_CFG_INITRD_ADDR=0x0a and
            // FW_CFG_INITRD_SIZE=0x0b; both are little-endian u32 values.
            info.initrd_base = fw_cfg_read_u32(0x0a);
            info.initrd_size = fw_cfg_read_u32(0x0b);

            if (info.initrd_base != 0 && info.initrd_size != 0)
                console::write_line("ASTIA SPARC SUN4M GENERIC: INITRD HANDOFF");
        }

        u32 ram_limit(const astia::boot::sparc::sun4m::boot_info& info) {
            u32 limit = 0;

            for (u32 index = 0; index < info.memory_count; ++index) {
                const u32 end = info.memory[index].base + info.memory[index].size;
                if (end > limit)
                    limit = end;
            }

            return limit;
        }

        /// Polled ESCC ttya console for the generic kernel.  The stage console
        /// owns the register access; this adapts it to the device layer.
        class escc_console_backend final : public astia::dev::console_backend {
            public:
            bool write_byte(astia::u8 byte) override {
                console::write(static_cast<char>(byte));

                return true;
            }
        };

        escc_console_backend console_backend{};
    } // namespace

    bool prepare(u32 romvec, u32 debug_vector) {
        (void) debug_vector;

        if (romvec == 0 || (romvec & 3) != 0 || romvec < platform::prom_client_base ||
            (romvec - platform::prom_client_base) >= platform::prom_client_window)
            return false;

        state& st = boot_state();

        const u32 putchar =
            *reinterpret_cast<const volatile u32*>(static_cast<usz>(romvec + 0x54));

        console::use_firmware(putchar);
        console::write_line("ASTIA SPARC SUN4M GENERIC: EARLY BOOT");

        if (handoff::parse(romvec, st.parsed) != handoff::error::none) {
            console::write_line("handoff: parse error");

            return false;
        }

        console::write_line("ASTIA SPARC SUN4M GENERIC: HANDOFF OK");
        read_initrd_handoff(st.parsed);

        if (!astia::arch::sparc::mmu::enable_identity(
                ram_limit(st.parsed), platform::obio_base,
                platform::obio_base + platform::obio_window))
            return false;

        console::use_escc(st.parsed.console_base);
        console::write_line("ASTIA SPARC SUN4M GENERIC: MMU ON");

        // The firmware leaves the per-CPU timer asserting its level-14
        // input.  The bring-up stage acknowledges it; the generic kernel
        // disables it so an interrupt cannot arrive before the generic trap
        // router exists.
        astia::plat::sparc_sun4m::timer::set_limit(platform::cpu_timer_base, 0);

        // Adopt the live identity map as the kernel address space: clone its
        // top-level entries into a fresh SRMMU context and switch to it.  The
        // generic memory subsystem maps heap frames through this map.
        *astia::arch::kernel_page_map() = astia::arch::page_map::create();

        if (!astia::arch::kernel_page_map()->valid())
            return false;

        astia::arch::kernel_page_map()->activate();

        if (!fill_boot_info(st.parsed, st.generic))
            return false;

        console::write_line("ASTIA SPARC SUN4M GENERIC: ENTERING KERNEL");

        (void) astia::dev::register_console("/dev/ttya", &console_backend);

        return true;
    }

    const astia::boot::boot_info& info() {
        return boot_state().generic;
    }

    const astia::boot::sparc::sun4m::boot_info& platform_info() {
        return boot_state().parsed;
    }

    astia::dev::console_backend* serial_console_backend() {
        return &console_backend;
    }

    bool serial_console_enable_receive() {
        // The ESCC driver is transmit-only; wiring the receive interrupt
        // through the Slavio controller is a later milestone.
        return false;
    }

    void serial_console_irq(void*) {}
} // namespace astia::boot::sparc::sun4m::early
