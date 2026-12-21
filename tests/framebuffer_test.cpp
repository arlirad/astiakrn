#include "framebuffer_renderer.hpp"
#include "psf_font.hpp"
#include "test.hpp"

namespace {
    struct fixture {
        astia::u8 bytes[4 + 256 * 8]{};

        fixture() {
            bytes[0] = 0x36;
            bytes[1] = 0x04;
            bytes[3] = 8;

            for (astia::u32 row = 0; row < 8; ++row) {
                bytes[4 + 65 * 8 + row] = 0x80;
            }
        }
    };

    astia::boot::framebuffer_info info() {
        return {1, 16, 16, 64, astia::boot::framebuffer_pixel_format::rgbx8888};
    }

    astia::gfx::canvas canvas(const astia::boot::framebuffer_info& info,
                              astia::u8*                           pixels) {
        return {pixels, info.width, info.height, info.pitch, info.pixel_format};
    }

    bool attach(astia::dev::framebuffer_renderer&    renderer,
                const astia::boot::framebuffer_info& info, astia::u8* pixels,
                const astia::dev::psf_font& font) {
        return renderer.attach(canvas(info, pixels), font, info.height);
    }

    astia::u8* pixel(astia::u8* buffer, astia::u32 x, astia::u32 y) {
        return buffer + y * 64 + x * 4;
    }

    astia::u8* packed_pixel(astia::u8* buffer, astia::u32 x, astia::u32 y) {
        return buffer + y * 48 + x * 3;
    }
}

ASTIA_TEST(psf1_fixture_reader_validates_glyph_bounds) {
    fixture              fixture;
    astia::dev::psf_font font;

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(font.glyph_height() == 8);
    ASTIA_CHECK(font.glyph(65) != nullptr && font.glyph(65)[0] == 0x80);
    ASTIA_CHECK(font.glyph(256) == nullptr);
    ASTIA_CHECK(!font.load({fixture.bytes, 4 + 255 * 8}));
}

ASTIA_TEST(framebuffer_renderer_draws_glyph_pixels_and_palette_colours) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));
    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 170);
    ASTIA_CHECK(pixel(pixels, 0, 0)[1] == 170);
    ASTIA_CHECK(pixel(pixels, 1, 0)[0] == 5);

    const astia::u8 ansi[] = {0x1b, '[', '2', 'J', 0x1b, '[', 'H',
                              0x1b, '[', '3', '1', 'm',  'A'};

    for (astia::u8 byte : ansi) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 170);
    ASTIA_CHECK(pixel(pixels, 0, 0)[1] == 0);
    ASTIA_CHECK(renderer.foreground() == 4);
}

ASTIA_TEST(framebuffer_renderer_hidden_keeps_its_grid_and_repaints_when_shown) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    // attach() draws the cursor; start from a blank surface.
    for (auto& byte : pixels) {
        byte = 0;
    }

    renderer.set_visible(false);

    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 0);

    renderer.set_visible(true);

    ASTIA_CHECK(renderer.visible());
    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 170);
    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(pixel(pixels, 8, 0)[0] == 170);
}

ASTIA_TEST(framebuffer_renderer_rebind_keeps_the_grid) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};
    astia::u8                        scratch[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(renderer.cursor_column() == 1);

    const astia::boot::framebuffer_info frame = info();
    const astia::gfx::canvas next{scratch, frame.width, frame.height, frame.pitch,
                                  frame.pixel_format};

    ASTIA_CHECK(renderer.rebind(next));
    ASTIA_CHECK(renderer.cursor_column() == 1);
    ASTIA_CHECK(renderer.write_byte('A'));

    renderer.set_visible(false);
    renderer.set_visible(true);

    // Both cells survived the rebind and repaint into the new canvas.
    ASTIA_CHECK(pixel(scratch, 0, 0)[0] == 170);
    ASTIA_CHECK(pixel(scratch, 8, 0)[0] == 170);
}

ASTIA_TEST(framebuffer_renderer_tracks_cursor_and_scrolls_cells) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    for (const astia::u8 byte : {'A', '\n', 'A', '\n', 'A'}) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.cursor_column() == 1);
    ASTIA_CHECK(renderer.cursor_row() == 1);
    ASTIA_CHECK(pixel(pixels, 0, 8)[0] == 170);
}

ASTIA_TEST(framebuffer_renderer_defers_the_wrap_at_the_last_column) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    // Two columns: after the second character the cursor stays in the last
    // column until something else arrives.
    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(renderer.cursor_row() == 0);
    ASTIA_CHECK(renderer.cursor_column() == 1);

    // CR cancels the pending wrap instead of moving to the next line.
    ASTIA_CHECK(renderer.write_byte('\r'));
    ASTIA_CHECK(renderer.cursor_row() == 0);
    ASTIA_CHECK(renderer.cursor_column() == 0);

    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(renderer.cursor_row() == 0);

    // Only the character after the pending wrap starts a new line.
    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(renderer.cursor_row() == 1);
    ASTIA_CHECK(renderer.cursor_column() == 1);
}

ASTIA_TEST(framebuffer_renderer_scroll_moves_pixels_and_clears_last_row) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    for (const astia::u8 byte : {'A', '\n', 'A', '\n'}) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.cursor_row() == 1);
    ASTIA_CHECK(renderer.cursor_column() == 0);
    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 170);
    ASTIA_CHECK(pixel(pixels, 0, 8)[0] == 5);
}

ASTIA_TEST(framebuffer_renderer_scroll_moves_packed_pixels) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 48]{};
    auto                             info24 = astia::boot::framebuffer_info{
        1, 16, 16, 48, astia::boot::framebuffer_pixel_format::bgr888};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info24, pixels, font));

    for (const astia::u8 byte : {'A', '\n', 'A', '\n'}) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(packed_pixel(pixels, 0, 0)[0] == 170);
    ASTIA_CHECK(packed_pixel(pixels, 0, 8)[0] == 14);
}

ASTIA_TEST(framebuffer_renderer_rejects_missing_or_unsafe_surface) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(!attach(renderer, info(), nullptr, font));

    auto bad = info();

    bad.pitch = 8;

    ASTIA_CHECK(!attach(renderer, bad, pixels, font));
    ASTIA_CHECK(!renderer.write_byte('A'));
}

ASTIA_TEST(framebuffer_renderer_scroll_handles_unaligned_pitch) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 51]{};
    auto                             info_odd = astia::boot::framebuffer_info{
        1, 16, 16, 51, astia::boot::framebuffer_pixel_format::bgr888};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info_odd, pixels, font));

    for (const astia::u8 byte : {'A', '\n', 'A'}) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.columns() == 2);
    ASTIA_CHECK(renderer.rows() == 2);
    ASTIA_CHECK(renderer.cursor_row() == 1);
    ASTIA_CHECK(renderer.cursor_column() == 1);
    ASTIA_CHECK(pixels[8 * 51] == 170);
    ASTIA_CHECK(renderer.write_byte('\n'));

    ASTIA_CHECK(pixels[0] == 170);
    ASTIA_CHECK(pixels[8 * 51] == 14);
}

ASTIA_TEST(framebuffer_renderer_draws_24_bit_bgr_pixels) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 48]{};
    auto                             info24 = astia::boot::framebuffer_info{
        1, 16, 16, 48, astia::boot::framebuffer_pixel_format::bgr888};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info24, pixels, font));
    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(packed_pixel(pixels, 0, 0)[0] == 170);
    ASTIA_CHECK(packed_pixel(pixels, 0, 0)[1] == 170);
    ASTIA_CHECK(packed_pixel(pixels, 1, 0)[2] == 5);
}

ASTIA_TEST(framebuffer_renderer_consumes_escape_intermediates) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    // ESC ( B selects the ASCII charset, ESC ) 0 the line-drawing one,
    // ESC # 8 fills the screen with E and ESC 7 saves the cursor.  Their
    // final byte belongs to the sequence and must not be printed.
    const astia::u8 bytes[] = {0x1b, '(', 'B', 0x1b, ')', '0', 0x1b, '#', '8', 0x1b, '7'};

    for (astia::u8 byte : bytes) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.cursor_column() == 0);
    ASTIA_CHECK(renderer.cursor_row() == 0);
}

ASTIA_TEST(framebuffer_renderer_consumes_osc_titles) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    // ESC ] 0 ; title BEL sets the window title; the payload is not output.
    const astia::u8 bytes[] = {0x1b, ']', '0', ';', 't', 'i', 't', 'l', 'e', 0x07};

    for (astia::u8 byte : bytes) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.cursor_column() == 0);
    ASTIA_CHECK(renderer.cursor_row() == 0);
}

ASTIA_TEST(framebuffer_renderer_erases_display_from_the_cursor) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    ASTIA_CHECK(renderer.write_byte('A'));

    // The cursor sits after 'A' at (1,0).  Erase-below keeps what is above
    // and left of the cursor; only the cell under it and the rest of the
    // screen go away.
    const astia::u8 erase_below[] = {0x1b, '[', 'J'};

    for (astia::u8 byte : erase_below) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.cursor_column() == 1);
    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 170);
    ASTIA_CHECK(pixel(pixels, 8, 0)[0] == 5);

    // Erase-above clears from the start through the cursor itself.
    const astia::u8 erase_above[] = {0x1b, '[', '1', 'J'};

    for (astia::u8 byte : erase_above) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 5);
    ASTIA_CHECK(pixel(pixels, 8, 0)[0] == 5);
}

ASTIA_TEST(framebuffer_renderer_switches_to_the_alternate_screen) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 170);

    const astia::u8 enter[] = {0x1b, '[', '?', '1', '0', '4', '9', 'h'};

    for (astia::u8 byte : enter) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 5);
    ASTIA_CHECK(renderer.write_byte('A'));
    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 170);

    const astia::u8 leave[] = {0x1b, '[', '?', '1', '0', '4', '9', 'l'};

    for (astia::u8 byte : leave) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    // The primary screen and the cursor come back.
    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 170);
    ASTIA_CHECK(renderer.cursor_column() == 1);
}

ASTIA_TEST(framebuffer_renderer_inserts_deletes_and_erases_characters) {
    fixture              fixture;
    astia::dev::psf_font font;
    astia::u8            pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));

    {
        // Erase one character under the cursor: the neighbour stays.
        astia::dev::framebuffer_renderer renderer;

        ASTIA_CHECK(attach(renderer, info(), pixels, font));
        ASTIA_CHECK(renderer.write_byte('A'));
        ASTIA_CHECK(renderer.write_byte('A'));

        const astia::u8 home[]  = {0x1b, '[', 'H'};
        const astia::u8 erase[] = {0x1b, '[', '1', 'X'};

        for (astia::u8 byte : home) {
            ASTIA_CHECK(renderer.write_byte(byte));
        }

        for (astia::u8 byte : erase) {
            ASTIA_CHECK(renderer.write_byte(byte));
        }

        ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 5);
        ASTIA_CHECK(pixel(pixels, 8, 0)[0] == 170);
    }

    {
        // Insert shifts the existing cell right.
        astia::dev::framebuffer_renderer renderer;

        for (astia::usz i = 0; i < sizeof pixels; ++i) {
            pixels[i] = 0;
        }

        ASTIA_CHECK(attach(renderer, info(), pixels, font));
        ASTIA_CHECK(renderer.write_byte('A'));

        const astia::u8 home[]   = {0x1b, '[', 'H'};
        const astia::u8 insert[] = {0x1b, '[', '1', '@'};

        for (astia::u8 byte : home) {
            ASTIA_CHECK(renderer.write_byte(byte));
        }

        for (astia::u8 byte : insert) {
            ASTIA_CHECK(renderer.write_byte(byte));
        }

        ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 5);
        ASTIA_CHECK(pixel(pixels, 8, 0)[0] == 170);
    }

    {
        // Delete pulls the next cell left.
        astia::dev::framebuffer_renderer renderer;

        for (astia::usz i = 0; i < sizeof pixels; ++i) {
            pixels[i] = 0;
        }

        ASTIA_CHECK(attach(renderer, info(), pixels, font));
        ASTIA_CHECK(renderer.write_byte('A'));
        ASTIA_CHECK(renderer.write_byte('A'));

        const astia::u8 home[]   = {0x1b, '[', 'H'};
        const astia::u8 remove[] = {0x1b, '[', '1', 'P'};

        for (astia::u8 byte : home) {
            ASTIA_CHECK(renderer.write_byte(byte));
        }

        for (astia::u8 byte : remove) {
            ASTIA_CHECK(renderer.write_byte(byte));
        }

        ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 170);
        ASTIA_CHECK(pixel(pixels, 8, 0)[0] == 5);
    }
}

ASTIA_TEST(framebuffer_renderer_consumes_extended_colour_arguments) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    // 38;5;1 selects a palette colour, it does not mean bold.
    const astia::u8 indexed[] = {0x1b, '[', '3', '8', ';', '5', ';', '1', 'm'};

    for (astia::u8 byte : indexed) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.foreground() == 7);

    const astia::u8 truecolour[] = {0x1b, '[', '4', '8', ';', '2', ';',
                                    '1',  ';', '2', ';', '3', 'm'};

    for (astia::u8 byte : truecolour) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.background() == 0);

    const astia::u8 bold[] = {0x1b, '[', '1', 'm'};

    for (astia::u8 byte : bold) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.foreground() == 15);
}

ASTIA_TEST(framebuffer_renderer_saves_and_restores_the_cursor) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    ASTIA_CHECK(renderer.write_byte('A'));

    const astia::u8 save[]    = {0x1b, '7'};
    const astia::u8 move[]    = {0x1b, '[', '2', ';', '2', 'H'};
    const astia::u8 restore[] = {0x1b, '8'};

    for (astia::u8 byte : save) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    for (astia::u8 byte : move) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.cursor_row() == 1 && renderer.cursor_column() == 1);

    for (astia::u8 byte : restore) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.cursor_row() == 0 && renderer.cursor_column() == 1);
}

ASTIA_TEST(framebuffer_renderer_ignores_del_and_groups_utf8) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    ASTIA_CHECK(renderer.write_byte(0x7f));
    ASTIA_CHECK(renderer.cursor_column() == 0 && renderer.cursor_row() == 0);

    // Two bytes of one UTF-8 character produce one placeholder, not two.
    ASTIA_CHECK(renderer.write_byte(0xc3));
    ASTIA_CHECK(renderer.write_byte(0xa9));

    ASTIA_CHECK(renderer.cursor_column() == 1 && renderer.cursor_row() == 0);
}

ASTIA_TEST(framebuffer_renderer_inserts_lines_inside_the_region) {
    fixture                          fixture;
    astia::dev::psf_font             font;
    astia::dev::framebuffer_renderer renderer;
    astia::u8                        pixels[16 * 64]{};

    ASTIA_CHECK(font.load({fixture.bytes, sizeof(fixture.bytes)}));
    ASTIA_CHECK(attach(renderer, info(), pixels, font));

    ASTIA_CHECK(renderer.write_byte('A'));

    const astia::u8 second_row[] = {0x1b, '[', '2', ';', '1', 'H'};

    for (astia::u8 byte : second_row) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(renderer.write_byte('A'));

    const astia::u8 home[]   = {0x1b, '[', 'H'};
    const astia::u8 insert[] = {0x1b, '[', '1', 'L'};

    for (astia::u8 byte : home) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    for (astia::u8 byte : insert) {
        ASTIA_CHECK(renderer.write_byte(byte));
    }

    ASTIA_CHECK(pixel(pixels, 0, 0)[0] == 5);
    ASTIA_CHECK(pixel(pixels, 0, 8)[0] == 170);
}
