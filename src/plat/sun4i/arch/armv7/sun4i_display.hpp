#pragma once

#include <astia/common.hpp>

// Allwinner A10 LCD bring-up: TCON0 drives the panel's parallel RGB
// interface and display-engine backend 0 (DE-BE0) scans a single
// XRGB8888 layer out of DRAM.  Register sources: A10 User Manual (TCON
// pp.399-405, DE-BE0 p.64) and the mainline sun4i DRM driver.
namespace astia::plat::sun4i::display {
    /// The tablet's panel, measured from the running vendor kernel through
    /// FBIOGET_VSCREENINFO: 1024x600 at 32 bpp, 45 MHz pixel clock,
    /// HBP/HFP/HSW 159/160/1 and VBP/VFP/VSW 22/12/1 (HT 1344, VT 635).
    struct panel_mode {
        u32 width;
        u32 height;
        u32 pixel_clock_hz;
        u32 h_back_porch;
        u32 h_front_porch;
        u32 h_sync;
        u32 v_back_porch;
        u32 v_front_porch;
        u32 v_sync;
    };

    constexpr panel_mode panel{1024, 600, 45000000, 159, 160, 1, 22, 12, 1};

    constexpr u32 bytes_per_pixel = 4;
    constexpr u32 pitch_bytes     = panel.width * bytes_per_pixel;

    /// Height of the loader's raster when it is adopted: on the Chuwi V7 the
    /// loader scans 1024x768 while the panel shows 1024x600.  The whole frame
    /// is reserved so the frontend DMA never runs past the buffer;
    /// loader_geometry_matches() keeps the loader within it.
    constexpr u32 adopted_scanout_height = 768;

    /// Scanout memory: exactly the visible frame.  The console renders a
    /// linear buffer (there is no ring panning yet), and the frame allocator
    /// reserves `framebuffer.pitch * framebuffer.height` for the published
    /// framebuffer, so the two sizes must agree.
    constexpr u64 framebuffer_bytes = static_cast<u64>(pitch_bytes) * panel.height;

    /// Extent reserved for the scanout.  When adopting the loader's raster the
    /// scanout is whatever mode the loader runs - on this tablet 1024x768,
    /// taller than the visible panel - so its whole frame is reserved and the
    /// frontend DMA stays inside it.  A function, not a constant: the option
    /// is a build-wide definition and every user of this header must see the
    /// same value.
    u64 scanout_bytes();

    /// Placement granularity of the reserved scanout.
    constexpr u64 framebuffer_alignment = 0x1000;

    /// Program the pin mux, clocks, TCON0 and DE-BE0 to scan `framebuffer`
    /// out of DRAM, and enable the raster.  `framebuffer` must be a DRAM
    /// address aligned for the layer address registers and `bytes` must cover
    /// the visible frame; on any mismatch nothing is programmed and the
    /// function returns false.
    bool initialize(u64 framebuffer, u64 bytes);

    /// Point the scanout at `source_y` rows into the framebuffer.
    void set_source_y(u32 source_y);

    /// Pixel-clock frequency programmed by initialize(), for tests.
    u32 pixel_clock_hz();

    /// Blank the layer again (used by the smoke tests before powering off).
    void disable();

} // namespace astia::plat::sun4i::display
