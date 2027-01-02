#include "psp_fb.hpp"

#include "board.hpp"

extern "C" const astia::u8 astia_psp_font_psf[];

namespace astia::plat::psp::fb {
    namespace {
        constexpr u32 glyph_width  = 8;
        constexpr u32 glyph_height = 16;
        constexpr u32 columns      = screen_width / glyph_width;
        constexpr u32 rows         = screen_height / glyph_height;
        constexpr u32 psf1_header  = 4;
        constexpr u32 foreground   = 0xFFE0E0E0u;
        constexpr u32 background   = 0xFF200000u; // ABGR: dark blue

        bool ready      = false;
        u32  cursor_col = 0;
        u32  cursor_row = 0;

        volatile u32* pixel_row(u32 y) {
            return reinterpret_cast<volatile u32*>(static_cast<usz>(vram_base)) +
                   y * screen_stride;
        }

        void draw_glyph(u32 col, u32 row, u8 code) {
            const u8* glyph = astia_psp_font_psf + psf1_header + code * glyph_height;

            for (u32 y = 0; y < glyph_height; ++y) {
                volatile u32* line =
                    pixel_row(row * glyph_height + y) + col * glyph_width;

                const u8 bits = glyph[y];

                for (u32 x = 0; x < glyph_width; ++x) {
                    line[x] = (bits & (0x80u >> x)) != 0 ? foreground : background;
                }
            }
        }

        void clear_rows(u32 first, u32 count) {
            for (u32 y = first * glyph_height; y < (first + count) * glyph_height; ++y) {
                volatile u32* line = pixel_row(y);

                for (u32 x = 0; x < screen_width; ++x) {
                    line[x] = background;
                }
            }
        }

        void scroll() {
            for (u32 y = 0; y < (rows - 1) * glyph_height; ++y) {
                volatile u32*       to   = pixel_row(y);
                const volatile u32* from = pixel_row(y + glyph_height);

                for (u32 x = 0; x < screen_width; ++x) {
                    to[x] = from[x];
                }
            }

            clear_rows(rows - 1, 1);
        }

        void newline() {
            cursor_col = 0;

            if (++cursor_row == rows) {
                scroll();

                cursor_row = rows - 1;
            }
        }
    } // namespace

    bool initialize() {
        // PSF1: magic 0x36 0x04, mode, bytes per glyph.
        if (astia_psp_font_psf[0] != 0x36 || astia_psp_font_psf[1] != 0x04 ||
            astia_psp_font_psf[3] != glyph_height)
            return false;

        clear_rows(0, rows);

        write32(dmacplus_base + lcd_framebuffer, vram_base);
        write32(dmacplus_base + lcd_pixel_format, lcd_format_abgr8888);
        write32(dmacplus_base + lcd_width, screen_width);
        write32(dmacplus_base + lcd_stride, screen_stride);
        write32(dmacplus_base + lcd_flags, lcd_flag_enabled);

        cursor_col = 0;
        cursor_row = 0;
        ready      = true;

        return true;
    }

    void putc(char c) {
        if (!ready)
            return;

        if (c == '\n') {
            newline();

            return;
        }

        if (c == '\r')
            return;

        draw_glyph(cursor_col, cursor_row, static_cast<u8>(c));

        if (++cursor_col == columns)
            newline();
    }

    void write(const char* text) {
        while (*text != '\0') {
            putc(*text++);
        }
    }
} // namespace astia::plat::psp::fb
