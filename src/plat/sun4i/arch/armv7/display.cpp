#include <astia/log.hpp>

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

        // DE-FE0: the frontend channel whose scanout DMA address the loader
        // programs.  On the A10 this is the address the display actually reads
        // from; the backend layer address registers read back as zero on
        // hardware.
        constexpr u32 fe_ch0_addr             = 0x020;
        constexpr u32 fe_frame_ctrl           = 0x004;
        constexpr u32 fe_frame_ctrl_reg_rdy   = 1u << 0;  // latch the registers
        constexpr u32 fe_frame_ctrl_frm_start = 1u << 16; // start the frame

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

        // PIO: one 0x24-byte register block per port; Port D carries the LCD0
        // pins (PD0-PD27, function 2).  Each pin owns one 4-bit field in the
        // four config registers, so all-2 nibbles mux the whole bus at once.
        constexpr u32 pio_port_d       = 0x6c;
        constexpr u32 pio_pin_function = 2;
        constexpr u32 pio_function_bits =
            pio_pin_function * 0x11111111u; // one 4-bit field per pin

#if defined(ASTIA_SUN4I_LCD_ADOPT) && ASTIA_SUN4I_LCD_ADOPT
        // The loader already scans the panel out through DE-FE0.  Keep its
        // TCON0 and DE configuration and only point the DMA at our buffer.
        constexpr bool loader_owns_display = true;
#else
        constexpr bool loader_owns_display = false;
#endif

        u64 scanout_base = 0;

        // Set only once the loader's geometry has actually been adopted; a
        // mismatch falls back to the full bring-up path.
        bool loader_scanout_adopted = false;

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

        // The frontend holds the scanout address as a plain 32-bit pointer.
        // frame_ctrl bit0 (REG_RDY) latches the new registers and bit16
        // (FRM_START) starts the frame.  The loader leaves FRM_START set, so
        // the latch write must keep it: clearing it stops the pipeline.
        // Wait for a pending latch to clear, write the address, then latch and
        // start with one full-word write instead of a read-modify-write.
        void program_frontend_address(u64 address) {
            volatile u32* const fe = reinterpret_cast<volatile u32*>(de_fe0_base);

            for (u32 spin = 0; spin < 1000000; ++spin) {
                if ((fe[fe_frame_ctrl / 4] & fe_frame_ctrl_reg_rdy) == 0)
                    break;
            }

            fe[fe_ch0_addr / 4] = static_cast<u32>(address);

            // There is no vblank sync here: the first frame after the switch
            // can tear.
            fe[fe_frame_ctrl / 4] = fe_frame_ctrl_reg_rdy | fe_frame_ctrl_frm_start;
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

        // Can the loader's raster be adopted?  Its mode need not equal the
        // panel's compiled mode: on this tablet U-Boot scans 1024x768 while
        // the panel shows 1024x600.  What must agree is the horizontal
        // timing and layer width (they define the pitch our console draws
        // with), the layer format must be the 32-bpp mode the console draws,
        // the raster and the layer must be running, and the loader's frame
        // must fit the reserved scanout so the frontend DMA never leaves it.
        bool loader_geometry_matches() {
            const bool raster_running = (*tcon(gctl) & gctl_enable) != 0 &&
                                        (*tcon(tcon0_ctl) & tcon0_ctl_enable) != 0;

            const u32  modctl_value = *debe(modctl);
            const bool layer_running =
                (modctl_value & (modctl_enable | modctl_start | modctl_layer0)) ==
                (modctl_enable | modctl_start | modctl_layer0);

            const u32 loader_width  = (*tcon(basic0) >> 16) + 1;
            const u32 loader_height = (*tcon(basic0) & 0xffff) + 1;
            const u32 loader_ht     = (*tcon(basic1) >> 16) + 1;
            const u32 layer_width   = (*debe(laysize) & 0xffff) + 1;

            // Line width is in bits.  The loader leaves it zero on this
            // tablet, which the hardware reads as the layer width at 32 bpp;
            // a real value must equal our pitch or the console's rows would
            // not line up with the scanout.
            const u32 line_width_bits = *debe(laylinewidth);
            const u64 line_width =
                line_width_bits == 0 ? pitch_bytes : line_width_bits / 8;

            // ATTR1 zero is the loader's default, a 32-bpp mode (the console
            // renders correctly into it); the other accepted value is the
            // XRGB8888 mode the non-adopt path programs.
            const u32  format    = *debe(attctl1);
            const bool format_ok = format == 0 || format == attctl1_xrgb8888;

            return raster_running && layer_running && format_ok &&
                   loader_width == panel.width && loader_ht == horizontal_total() &&
                   layer_width == panel.width &&
                   loader_height <= adopted_scanout_height && line_width == pitch_bytes;
        }
    } // namespace

    u64 scanout_bytes() {
#if defined(ASTIA_SUN4I_LCD_ADOPT) && ASTIA_SUN4I_LCD_ADOPT
        // The loader scans a taller frame than the panel shows; reserve its
        // whole frame so the frontend DMA never runs past the buffer.
        return static_cast<u64>(pitch_bytes) * adopted_scanout_height;
#else
        return framebuffer_bytes;
#endif
    }

    bool initialize(u64 framebuffer, u64 bytes) {
        constexpr u32 address_alignment = 32; // layer address registers hold bits 31:3

        if (framebuffer == 0 || (framebuffer % address_alignment) != 0 ||
            bytes < scanout_bytes())
            return false;

        scanout_base = framebuffer;

        // Panel rails first: power on, backlight off, PWM idle.
        panel::prepare();

        if (loader_owns_display) {
            // Keep the loader's TCON0 timing and DE-BE0 layer: it is already
            // scanning the panel out.  Only the frontend DMA address is ours,
            // so the loader's raster reads the buffer the console draws into.
            // Un-gate the display clocks before reading TCON/DE/FE: touching
            // a gated peripheral can hang the A10 bus.
            ccu::enable_tcon0();
            ccu::enable_display_engine();
            ccu::enable_display_frontend();

            if (loader_geometry_matches()) {
                loader_scanout_adopted = true;

                // The framebuffer is mapped cached: write the console's pixels
                // back before the display engine reads them.
                constexpr u64 visible_bytes =
                    static_cast<u64>(pitch_bytes) * panel.height;

                astia::arch::armv7::cache::clean_data(framebuffer, visible_bytes);

                program_frontend_address(framebuffer);

                panel::enable();

                return true;
            }

            astia::log::context<"sun4i">::child<"display">::warning(
                "loader display mode does not match the panel; reprogramming");
        }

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

        // Raster is running: only now turn the backlight on.
        panel::enable();

        return true;
    }

    void set_source_y(u32 source_y) {
        if (scanout_base == 0)
            return;

        const u64 address = scanout_base + static_cast<u64>(source_y) * pitch_bytes;

        if (loader_scanout_adopted) {
            astia::arch::armv7::cache::clean_data(scanout_base, framebuffer_bytes);
            program_frontend_address(address);
        }
        else {
            program_layer_address(address);
        }
    }

    u32 pixel_clock_hz() {
        return panel.pixel_clock_hz;
    }

    void disable() {
        // Light off first: the panel must never show the collapse of its own
        // raster.  Power stays until the controller is quiet.
        panel::backlight_off();

        // In adopt mode the TCON and DE belong to the loader; stopping them
        // would leave the hardware in a state the next boot does not expect.
        if (!loader_scanout_adopted) {
            *debe(modctl)    = 0;
            *tcon(tcon0_ctl) = 0;
            *tcon(gctl)      = 0;
        }

        panel::disable();
    }
} // namespace astia::plat::sun4i::display
