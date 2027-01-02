#pragma once

#include <astia/common.hpp>

// Text console on the 480x272 ABGR8888 framebuffer in VRAM, drawn with the
// kernel's 8x16 PSF1 font (src/dev/chr/tty/aex2_font.psf): 60x17 cells.
namespace astia::plat::psp::fb {
    /// Point the LCD at VRAM and clear it. Returns false if the font blob
    /// isn't a PSF1 file with 8x16 glyphs.
    bool initialize();
    void putc(char c);
    void write(const char* text);
} // namespace astia::plat::psp::fb
