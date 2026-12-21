#include "../../../../arch/armv7/cache.hpp"
#include "board.hpp"
#include "sun4i_ccu.hpp"
#include "sun4i_display.hpp"
#include "sun4i_panel.hpp"

namespace astia::plat::sun4i::display {
    namespace {
        // TCON0 register offsets (A10 User Manual pp.399-405).
        constexpr u32 gctl        = 0x000;
        constexpr u32 tcon0_ctl   = 0x040;
        constexpr u32 dclk        = 0x044;
        constexpr u32 basic0      = 0x048;
        constexpr u32 basic1      = 0x04c;
        constexpr u32 basic2      = 0x050;
        constexpr u32 basic3      = 0x054;
        constexpr u32 io_polarity = 0x088;
        constexpr u32 io_tristate = 0x08c;

        constexpr u32 gctl_enable      = 1u << 31;
        constexpr u32 tcon0_ctl_enable = 1u << 31;
        constexpr u32 dclk_gate        = 1u << 31;
        constexpr u32 dclk_divider_45m = 6; // 270 MHz / 6 = 45 MHz

        // Sync polarity recorded from the vendor framebuffer (FB sync = 0:
        // HSYNC/VSYNC active low, data enable active high).  The panel's
        // real polarity is unverified on hardware.
        constexpr u32 io_polarity_default = 0;

        // DE-BE0 register offsets (A10 User Manual p.64).
        constexpr u32 modctl       = 0x800;
        constexpr u32 dispsize     = 0x808;
        constexpr u32 laysize      = 0x810;
        constexpr u32 laycoor      = 0x820;
        constexpr u32 laylinewidth = 0x840;
        constexpr u32 layfb_l32add = 0x850;
        constexpr u32 layfb_h4add  = 0x860;
        constexpr u32 regbuffctl   = 0x870;
        constexpr u32 attctl0      = 0x890;
        constexpr u32 attctl1      = 0x8a0;

        constexpr u32 modctl_enable = 1u << 0;
        constexpr u32 modctl_start  = 1u << 1;
        constexpr u32 modctl_layer0 = 1u << 8;

        constexpr u32 regbuffctl_disable_autoload = 1u << 1;
        constexpr u32 regbuffctl_load             = 1u << 0;

        constexpr u32 attctl0_opaque_alpha = 0xff000000u;
        constexpr u32 attctl1_xrgb8888     = 0x00000900u;

        // DE-FE0: on the A10 the scanout DMA address lives here; the BE0
        // layer address registers read back as zero on hardware.
        constexpr u32 fe_ch0_addr         = 0x020;
        constexpr u32 fe_frame_ctrl       = 0x004;
        constexpr u32 fe_frame_ctrl_ready = 1u << 0;

        // PIO: one 0x24-byte register block per port; Port D carries the LCD0
        // pins (PD0-PD27, function 2).  Each pin owns one 4-bit field in the
        // four config registers, so all-2 nibbles mux the whole bus at once.
        constexpr u32 pio_port_d       = 0x6c;
        constexpr u32 pio_pin_function = 2;
        constexpr u32 pio_function_bits =
            pio_pin_function * 0x11111111u; // one 4-bit field per pin

        u64 scanout_base = 0;

        volatile u32* tcon(u32 offset) {
            return reinterpret_cast<volatile u32*>(tcon0_base + offset);
        }

        volatile u32* debe(u32 offset) {
            return reinterpret_cast<volatile u32*>(de_be0_base + offset);
        }

        void program_layer_address(u64 address) {
            *debe(layfb_l32add) = static_cast<u32>(address << 3);
            *debe(layfb_h4add)  = static_cast<u32>((address >> 29) & 0xfu);
        }

        void program_pin_mux() {
            volatile u32* const port =
                reinterpret_cast<volatile u32*>(pio_base + pio_port_d);

            ccu::enable_pio();

            // PD0-PD23: every pin is LCD0.
            for (u32 index = 0; index < 3; ++index) {
                port[index] = pio_function_bits;
            }

            // PD24-PD27: LCD0; leave the upper four pins alone.
            port[3] = (port[3] & 0xf0000000u) | (pio_function_bits & 0x0fffffffu);
        }

        constexpr u32 horizontal_total() {
            return panel.width + panel.h_back_porch + panel.h_front_porch + panel.h_sync;
        }

        constexpr u32 vertical_total() {
            return panel.height + panel.v_back_porch + panel.v_front_porch + panel.v_sync;
        }
    } // namespace

    bool initialize(u64 framebuffer, u64 bytes) {
        constexpr u32 address_alignment = 32; // layer address registers hold bits 31:3

        if (framebuffer == 0 || (framebuffer % address_alignment) != 0 ||
            bytes < framebuffer_bytes)
            return false;

        scanout_base = framebuffer;

        // Panel rails first: power on, backlight off, PWM idle.
        panel::prepare();

        // Keep the full bring-up path for boards whose loader leaves
        // the display off; this tablet's U-Boot already scans out.
        constexpr bool loader_owns_display = true;

        if (!loader_owns_display) {
            // 0. Route the LCD0 pins to the display controller.
            program_pin_mux();

            // 1. Quiet the output while the timing is reprogrammed.
            *tcon(gctl)        = 0;
            *tcon(tcon0_ctl)   = 0;
            *tcon(io_tristate) = ~0u;

            // 2. Clocks: 270 MHz video PLL, then the TCON0 and DE-BE0 gates.
            ccu::set_video_pll();
            ccu::enable_tcon0();
            ccu::enable_display_engine();

            // 3. TCON0 timing for the panel.
            *tcon(basic0) = ((panel.width - 1) << 16) | (panel.height - 1);
            *tcon(basic1) =
                ((horizontal_total() - 1) << 16) | (panel.h_back_porch + panel.h_sync - 1);
            *tcon(basic2) =
                ((2 * vertical_total()) << 16) | (panel.v_back_porch + panel.v_sync - 1);
            *tcon(basic3)      = ((panel.h_sync - 1) << 16) | (panel.v_sync - 1);
            *tcon(io_polarity) = io_polarity_default;
            *tcon(dclk)        = dclk_gate | dclk_divider_45m;

            // Clock delay: hold the data lines for the blanking time, capped at
            // the register maximum of 30 cycles.
            const u32 clock_delay =
                vertical_total() - panel.height > 30 ? 30 : vertical_total() - panel.height;

            *tcon(tcon0_ctl) = clock_delay << 4;

            // 4. Clear the visible frame to black and make it visible to the
            // display engine before the layer is enabled.
            auto* const pixels = reinterpret_cast<volatile u32*>(framebuffer);

            for (u64 offset = 0; offset < framebuffer_bytes; offset += 4) {
                pixels[offset / 4] = 0;
            }

            astia::arch::armv7::cache::clean_data(framebuffer, framebuffer_bytes);

            // 5. DE-BE0: one opaque XRGB8888 layer, output to LCD0 (TCON0).
            *debe(modctl)       = modctl_enable | modctl_start;
            *debe(dispsize)     = ((panel.height - 1) << 16) | (panel.width - 1);
            *debe(regbuffctl)   = regbuffctl_disable_autoload;
            *debe(laysize)      = ((panel.height - 1) << 16) | (panel.width - 1);
            *debe(laycoor)      = 0;
            *debe(laylinewidth) = pitch_bytes * 8;

            program_layer_address(framebuffer);

            *debe(attctl0) = attctl0_opaque_alpha;
            *debe(attctl1) = attctl1_xrgb8888;

            // Enable the layer before loading the shadow registers: a load with
            // the layer off would latch an unconfigured layer, and the enables in
            // MODCTL only reach the hardware through the load.
            *debe(modctl)     = modctl_enable | modctl_start | modctl_layer0;
            *debe(regbuffctl) = regbuffctl_disable_autoload | regbuffctl_load;

            // The load bit clears when the shadow registers have been latched.
            for (u32 spin = 0; spin < 100000; ++spin) {
                if ((*debe(regbuffctl) & regbuffctl_load) == 0)
                    break;
            }

            // 6. Enable the raster: pins first, then TCON0, then the global
            // controller.
            *tcon(io_tristate) = 0;
            *tcon(tcon0_ctl) |= tcon0_ctl_enable;
            *tcon(gctl) = gctl_enable;
        }

        // The A10 scanout DMA runs through the display frontend.
        volatile u32* const fe = reinterpret_cast<volatile u32*>(de_fe0_base);

        fe[fe_ch0_addr / 4]    = static_cast<u32>(framebuffer);
        fe[fe_frame_ctrl / 4] |= fe_frame_ctrl_ready;

        // Raster is running: only now turn the backlight on.
        panel::enable();

        return true;
    }

    u64 scanout_extent() {
        // The loader's TCON timing describes the mode it is scanning out.
        // Reserve at least that much so the frontend DMA never runs past the
        // end of DRAM.
        // The loader scans out a 1024x768x4 mode on this tablet (verified on
        // hardware: the display stays stable only when the whole 3 MiB fits
        // below the top of DRAM).  TCON must not be read here: this runs
        // during handoff parsing, before the device window is mapped.
        return 0x300000;
    }

    void set_source_y(u32 source_y) {
        if (scanout_base == 0)
            return;

        volatile u32* const fe = reinterpret_cast<volatile u32*>(de_fe0_base);

        fe[fe_ch0_addr / 4] =
            static_cast<u32>(scanout_base + static_cast<u64>(source_y) * pitch_bytes);
        fe[fe_frame_ctrl / 4] |= fe_frame_ctrl_ready;
    }

    u32 pixel_clock_hz() {
        return panel.pixel_clock_hz;
    }

    void disable() {
        *debe(modctl)    = 0;
        *tcon(tcon0_ctl) = 0;
        *tcon(gctl)      = 0;

        panel::disable();
    }
} // namespace astia::plat::sun4i::display
