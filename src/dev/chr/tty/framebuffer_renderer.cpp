#include "framebuffer_renderer.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/memory.hpp>

namespace astia::dev {
    namespace {
        constexpr u32 palette[16] = {
            0x050E0E, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0x7F00AA,
            0x7F4000, 0xAAAAAA, 0x555555, 0x2020E0, 0x20E020, 0x20E0E0,
            0xE02020, 0x7F00E0, 0xE0E020, 0xFFFFFF,
        };

        constexpr u32 min(u32 a, u32 b) {
            return a < b ? a : b;
        }

        constexpr u8 ansi_colour(u32 value) {
            constexpr u8 normal[8] = {0, 4, 2, 6, 1, 5, 3, 7};
            constexpr u8 bright[8] = {8, 12, 10, 14, 9, 13, 11, 15};

            return value < 40 ? normal[value - 30] : bright[value - 90];
        }
    }

    bool framebuffer_renderer::valid_canvas(const gfx::canvas& canvas,
                                            u32                visible_height) const {
        const u32 bytes_per_pixel =
            canvas.format == boot::framebuffer_pixel_format::rgb888 ||
                    canvas.format == boot::framebuffer_pixel_format::bgr888
                ? 3
                : 4;

        if (!canvas.valid() || canvas.width < 8 ||
            canvas.width > ~u32{0} / bytes_per_pixel ||
            canvas.pitch < canvas.width * bytes_per_pixel || canvas.width / 8 == 0)
            return false;

        if (canvas.width / 8 > max_columns)
            return false;

        if (visible_height == 0 || visible_height > canvas.height)
            return false;

        const u64 bytes = static_cast<u64>(canvas.pitch) * canvas.height;

        return bytes != 0 && bytes <= ~usz{0};
    }

    bool framebuffer_renderer::attach(const gfx::canvas& canvas, const psf_font& font,
                                      u32 visible_height, u32 ring_rows) {
        if (!valid_canvas(canvas, visible_height) || !font.valid() ||
            font.glyph_height() == 0)
            return false;

        const u32 columns = canvas.width / 8;
        const u32 rows    = visible_height / font.glyph_height();

        if (columns == 0 || rows == 0 || columns > max_columns || rows > max_rows)
            return false;

        if (ring_rows != 0 &&
            (ring_rows < rows ||
             static_cast<u64>(ring_rows) * font.glyph_height() > canvas.height))
            ring_rows = 0;

        _pixels         = static_cast<volatile u8*>(canvas.pixels);
        _canvas         = canvas;
        _font           = &font;
        _columns        = columns;
        _rows           = rows;
        _cursor_column  = 0;
        _cursor_row     = 0;
        _ring_rows      = ring_rows;
        _scroll_base    = 0;
        _row_bytes      = static_cast<usz>(canvas.pitch) * font.glyph_height();
        _cursor_drawn   = false;
        _wrap_pending   = false;
        _escape_state   = escape_state::normal;
        _scroll_top     = 0;
        _scroll_bottom  = _rows - 1;
        _cursor_visible = true;
        _alt_screen     = false;
        _utf8_remaining = 0;

        reset_attributes();
        reset_cells();

        if (_ring_rows != 0) {
            for (u32 row = 0; row < _ring_rows; ++row) {
                fill_row(row);
            }

            // Write-combining stores must reach memory before the display
            // scans the freshly mapped ring.
            astia::arch::cpu::flush_write_combining();

            if (_pan != nullptr)
                _pan(_pan_context, 0);
        }
        else {
            clear_screen();

            // The text grid rarely fills the last partial font row. Clear that
            // margin with the current background too; otherwise a fresh WB
            // buffer shows uninitialised memory as a noise strip at the bottom.
            const u32 text_height = _rows * font.glyph_height();

            if (text_height < _canvas.height)
                fill_pixel_rows(text_height, _canvas.height - text_height);
        }

        show_cursor();

        return true;
    }

    bool framebuffer_renderer::rebind(const gfx::canvas& canvas) {
        if (_font == nullptr || canvas.pixels == nullptr || canvas.pitch == 0 ||
            canvas.width < _columns * 8 || canvas.height < _rows * _font->glyph_height())
            return false;

        _pixels       = static_cast<volatile u8*>(canvas.pixels);
        _canvas       = canvas;
        _row_bytes    = static_cast<usz>(canvas.pitch) * _font->glyph_height();
        _cursor_drawn = false;

        return true;
    }

    void framebuffer_renderer::detach() {
        _pixels        = nullptr;
        _font          = nullptr;
        _columns       = 0;
        _rows          = 0;
        _cursor_column = 0;
        _cursor_row    = 0;
        _ring_rows     = 0;
        _scroll_base   = 0;
        _row_bytes     = 0;
        _pan           = nullptr;
        _pan_context   = nullptr;
        _cursor_drawn  = false;
        _wrap_pending  = false;
    }

    void framebuffer_renderer::set_visible(bool visible) {
        if (_visible == visible)
            return;

        _visible      = visible;
        _cursor_drawn = false;

        if (visible) {
            repaint();
            show_cursor();
        }
    }

    u32 framebuffer_renderer::ring_row(u32 row) const {
        if (_ring_rows == 0)
            return row;

        const u32 physical = _scroll_base + row;

        return physical >= _ring_rows ? physical - _ring_rows : physical;
    }

    usz framebuffer_renderer::row_offset(u32 row) const {
        return static_cast<usz>(ring_row(row)) * _font->glyph_height();
    }

    void framebuffer_renderer::fill_row(u32 physical_row) {
        if (_pixels == nullptr || _font == nullptr || physical_row >= _ring_rows)
            return;

        const u32 glyph_height = _font->glyph_height();
        const u32 first_y      = physical_row * glyph_height;
        const u32 value        = colour(_background);

        for (u32 y = 0; y < glyph_height; ++y) {
            for (u32 x = 0; x < _canvas.width; ++x) {
                pixel(x, first_y + y, value);
            }
        }
    }

    void framebuffer_renderer::reset_cells() {
        for (u32 row = 0; row < _rows; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                _cells[row * max_columns + column] = cell{' ', _foreground, _background};
            }
        }
    }

    void framebuffer_renderer::pixel(u32 x, u32 y, u32 value) const {
        if (!_visible || x >= _canvas.width || y >= _canvas.height)
            return;

        const bool packed = _canvas.format == boot::framebuffer_pixel_format::rgb888 ||
                            _canvas.format == boot::framebuffer_pixel_format::bgr888;
        const u32 bytes_per_pixel = packed ? 3 : 4;

        volatile u8* destination = _pixels + static_cast<usz>(y) * _canvas.pitch +
                                   static_cast<usz>(x) * bytes_per_pixel;

        const u8 r = static_cast<u8>(value >> 16);
        const u8 g = static_cast<u8>(value >> 8);
        const u8 b = static_cast<u8>(value);

        if (_canvas.format == boot::framebuffer_pixel_format::rgb888 ||
            _canvas.format == boot::framebuffer_pixel_format::rgbx8888) {
            destination[0] = r;
            destination[1] = g;
            destination[2] = b;
        }
        else {
            destination[0] = b;
            destination[1] = g;
            destination[2] = r;
        }

        // Opaque: the alpha byte is ignored by XRGB scanouts but honoured by
        // ARGB ones (the A10 display engine blends on it), and a transparent
        // console is never wanted.
        if (!packed)
            destination[3] = 0xff;
    }

    u32 framebuffer_renderer::colour(u8 index) const {
        return palette[index & 15];
    }

    void framebuffer_renderer::draw_cell(u32 column, u32 row) {
        if (column >= _columns || row >= _rows || _font == nullptr)
            return;

        const cell& value = _cells[row * max_columns + column];

        const u8* glyph = _font->glyph(value.character);

        const u32 glyph_height = _font->glyph_height();
        const usz base_y       = row_offset(row);

        for (u32 y = 0; y < glyph_height; ++y) {
            const u8 bits = glyph == nullptr ? 0 : glyph[y];

            for (u32 x = 0; x < 8; ++x) {
                const bool set = (bits & (0x80u >> x)) != 0;

                pixel(column * 8 + x, base_y + y,
                      colour(set ? value.foreground : value.background));
            }
        }
    }

    void framebuffer_renderer::clear_screen() {
        for (u32 row = 0; row < _rows; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                _cells[row * max_columns + column] = cell{' ', _foreground, _background};

                draw_cell(column, row);
            }
        }

        if (_ring_rows != 0 && _rows < _ring_rows)
            fill_row(ring_row(_rows));
    }

    void framebuffer_renderer::clear_line(u32 row, u32 first, u32 last) {
        if (row >= _rows)
            return;

        last = min(last, _columns);

        for (u32 column = min(first, _columns); column < last; ++column) {
            _cells[row * max_columns + column] = cell{' ', _foreground, _background};

            draw_cell(column, row);
        }
    }

    void framebuffer_renderer::hide_cursor() {
        if (_cursor_drawn) {
            draw_cell(_cursor_column, _cursor_row);

            _cursor_drawn = false;
        }
    }

    void framebuffer_renderer::show_cursor() {
        if (!_cursor_visible)
            return;

        if (_pixels == nullptr || _cursor_column >= _columns || _cursor_row >= _rows)
            return;

        const u32 y = row_offset(_cursor_row) + _font->glyph_height() - 1;

        for (u32 x = 0; x < 8; ++x) {
            pixel(_cursor_column * 8 + x, y, colour(_foreground));
        }

        _cursor_drawn = true;
    }

    void framebuffer_renderer::reset_attributes() {
        _foreground = 7;
        _background = 0;
    }

    void framebuffer_renderer::copy_pixel_rows(u32 destination_y, u32 source_y,
                                               u32 rows) {
        if (!_visible || rows == 0)
            return;

        const usz bytes = static_cast<usz>(rows) * _canvas.pitch;

        auto* destination =
            const_cast<u8*>(_pixels + static_cast<usz>(destination_y) * _canvas.pitch);
        const auto* source =
            const_cast<const u8*>(_pixels + static_cast<usz>(source_y) * _canvas.pitch);

        (void) memcpy(destination, source, bytes);
    }

    void framebuffer_renderer::fill_pixel_rows(u32 first_y, u32 rows) {
        const u32 value = colour(_background);
        const u32 end_y = min(first_y + rows, _canvas.height);

        for (u32 y = first_y; y < end_y; ++y) {
            for (u32 x = 0; x < _canvas.width; ++x) {
                pixel(x, y, value);
            }
        }
    }

    void framebuffer_renderer::index() {
        if (_cursor_row == _scroll_bottom)
            scroll_up(1);
        else if (_cursor_row + 1 < _rows)
            ++_cursor_row;
    }

    void framebuffer_renderer::reverse_index() {
        if (_cursor_row == _scroll_top)
            scroll_down(1);
        else if (_cursor_row > 0)
            --_cursor_row;
    }

    void framebuffer_renderer::scroll() {
        scroll_up(1);
    }

    void framebuffer_renderer::scroll_up(u32 count) {
        if (_rows == 0 || _font == nullptr || count == 0)
            return;

        const u32 bottom = min(_scroll_bottom, _rows - 1);
        const u32 top    = min(_scroll_top, bottom);
        const u32 height = bottom - top + 1;

        if (count > height)
            count = height;

        const bool ring_region = _ring_rows != 0 && top == 0 && bottom == _rows - 1;
        if (ring_region) {
            for (u32 step = 0; step < count; ++step) {
                if (++_scroll_base >= _ring_rows)
                    _scroll_base = 0;

                fill_row(ring_row(_rows - 1));
            }

            if (_rows < _ring_rows)
                fill_row(ring_row(_rows));

            if (_pan != nullptr)
                _pan(_pan_context, static_cast<usz>(_scroll_base) * _row_bytes);
        }

        const usz stride = static_cast<usz>(max_columns) * sizeof(cell);

        if (height > count)
            __builtin_memmove(&_cells[top * max_columns],
                              &_cells[(top + count) * max_columns],
                              static_cast<usz>(height - count) * stride);

        for (u32 row = bottom + 1 - count; row <= bottom; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                _cells[row * max_columns + column] = cell{' ', _foreground, _background};
            }
        }

        if (ring_region)
            return;

        const u32 glyph_height = _font->glyph_height();

        if (glyph_height != 0 &&
            static_cast<u64>(bottom + 1) * glyph_height <= _canvas.height) {
            copy_pixel_rows(top * glyph_height, (top + count) * glyph_height,
                            (height - count) * glyph_height);
            fill_pixel_rows((bottom + 1 - count) * glyph_height, count * glyph_height);

            return;
        }

        for (u32 row = top; row <= bottom; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                draw_cell(column, row);
            }
        }
    }

    void framebuffer_renderer::scroll_down(u32 count) {
        if (_rows == 0 || _font == nullptr || count == 0)
            return;

        const u32 bottom = min(_scroll_bottom, _rows - 1);
        const u32 top    = min(_scroll_top, bottom);
        const u32 height = bottom - top + 1;

        if (count > height)
            count = height;

        const bool ring_region = _ring_rows != 0 && top == 0 && bottom == _rows - 1;
        if (ring_region) {
            for (u32 step = 0; step < count; ++step) {
                _scroll_base = _scroll_base == 0 ? _ring_rows - 1 : _scroll_base - 1;

                fill_row(ring_row(0));
            }

            if (_pan != nullptr)
                _pan(_pan_context, static_cast<usz>(_scroll_base) * _row_bytes);
        }

        const usz stride = static_cast<usz>(max_columns) * sizeof(cell);

        if (height > count)
            __builtin_memmove(&_cells[(top + count) * max_columns],
                              &_cells[top * max_columns],
                              static_cast<usz>(height - count) * stride);

        for (u32 row = top; row < top + count; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                _cells[row * max_columns + column] = cell{' ', _foreground, _background};
            }
        }

        if (ring_region)
            return;

        const u32 glyph_height = _font->glyph_height();

        if (glyph_height != 0 &&
            static_cast<u64>(bottom + 1) * glyph_height <= _canvas.height) {
            copy_pixel_rows((top + count) * glyph_height, top * glyph_height,
                            (height - count) * glyph_height);
            fill_pixel_rows(top * glyph_height, count * glyph_height);

            return;
        }

        for (u32 row = top; row <= bottom; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                draw_cell(column, row);
            }
        }
    }

    void framebuffer_renderer::insert_lines(u32 count) {
        if (_cursor_row < _scroll_top || _cursor_row > _scroll_bottom)
            return;

        count = min(count, _scroll_bottom - _cursor_row + 1);

        const u32 rows   = _scroll_bottom - _cursor_row + 1 - count;
        const usz stride = static_cast<usz>(max_columns) * sizeof(cell);

        if (rows != 0)
            __builtin_memmove(&_cells[(_cursor_row + count) * max_columns],
                              &_cells[_cursor_row * max_columns],
                              static_cast<usz>(rows) * stride);

        for (u32 row = _cursor_row; row < _cursor_row + count; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                _cells[row * max_columns + column] = cell{' ', _foreground, _background};
            }
        }

        const u32 glyph_height = _font->glyph_height();

        if (glyph_height != 0 &&
            static_cast<u64>(_scroll_bottom + 1) * glyph_height <= _canvas.height) {
            copy_pixel_rows((_cursor_row + count) * glyph_height,
                            _cursor_row * glyph_height, rows * glyph_height);
            fill_pixel_rows(_cursor_row * glyph_height, count * glyph_height);

            return;
        }

        for (u32 row = _cursor_row; row <= _scroll_bottom; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                draw_cell(column, row);
            }
        }
    }

    void framebuffer_renderer::delete_lines(u32 count) {
        if (_cursor_row < _scroll_top || _cursor_row > _scroll_bottom)
            return;

        count = min(count, _scroll_bottom - _cursor_row + 1);

        const u32 rows   = _scroll_bottom - _cursor_row + 1 - count;
        const usz stride = static_cast<usz>(max_columns) * sizeof(cell);

        if (rows != 0)
            __builtin_memmove(&_cells[_cursor_row * max_columns],
                              &_cells[(_cursor_row + count) * max_columns],
                              static_cast<usz>(rows) * stride);

        for (u32 row = _scroll_bottom + 1 - count; row <= _scroll_bottom; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                _cells[row * max_columns + column] = cell{' ', _foreground, _background};
            }
        }

        const u32 glyph_height = _font->glyph_height();

        if (glyph_height != 0 &&
            static_cast<u64>(_scroll_bottom + 1) * glyph_height <= _canvas.height) {
            copy_pixel_rows(_cursor_row * glyph_height,
                            (_cursor_row + count) * glyph_height, rows * glyph_height);
            fill_pixel_rows((_scroll_bottom + 1 - count) * glyph_height,
                            count * glyph_height);

            return;
        }

        for (u32 row = _cursor_row; row <= _scroll_bottom; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                draw_cell(column, row);
            }
        }
    }

    void framebuffer_renderer::insert_characters(u32 count) {
        count = min(count, _columns - _cursor_column);
        if (count == 0)
            return;

        cell* row = &_cells[_cursor_row * max_columns];

        __builtin_memmove(&row[_cursor_column + count], &row[_cursor_column],
                          static_cast<usz>(_columns - _cursor_column - count) *
                              sizeof(cell));

        for (u32 column = _cursor_column; column < _cursor_column + count; ++column) {
            row[column] = cell{' ', _foreground, _background};
        }

        for (u32 column = _cursor_column; column < _columns; ++column) {
            draw_cell(column, _cursor_row);
        }
    }

    void framebuffer_renderer::delete_characters(u32 count) {
        count = min(count, _columns - _cursor_column);
        if (count == 0)
            return;

        cell* row = &_cells[_cursor_row * max_columns];

        __builtin_memmove(&row[_cursor_column], &row[_cursor_column + count],
                          static_cast<usz>(_columns - _cursor_column - count) *
                              sizeof(cell));

        for (u32 column = _columns - count; column < _columns; ++column) {
            row[column] = cell{' ', _foreground, _background};
        }

        for (u32 column = _cursor_column; column < _columns; ++column) {
            draw_cell(column, _cursor_row);
        }
    }

    void framebuffer_renderer::erase_characters(u32 count) {
        count = min(count, _columns - _cursor_column);

        cell* row = &_cells[_cursor_row * max_columns];

        for (u32 column = _cursor_column; column < _cursor_column + count; ++column) {
            row[column] = cell{' ', _foreground, _background};

            draw_cell(column, _cursor_row);
        }
    }

    void framebuffer_renderer::set_scroll_region(u32 top, u32 bottom) {
        if (bottom >= _rows)
            bottom = _rows - 1;

        if (top >= bottom) {
            top    = 0;
            bottom = _rows - 1;
        }

        _scroll_top    = top;
        _scroll_bottom = bottom;

        _cursor_row    = 0;
        _cursor_column = 0;
    }

    void framebuffer_renderer::save_cursor() {
        _saved_row           = _cursor_row;
        _saved_column        = _cursor_column;
        _saved_foreground    = _foreground;
        _saved_background    = _background;
        _saved_scroll_top    = _scroll_top;
        _saved_scroll_bottom = _scroll_bottom;
    }

    void framebuffer_renderer::restore_cursor() {
        _cursor_row    = min(_saved_row, _rows - 1);
        _cursor_column = min(_saved_column, _columns - 1);
        _foreground    = _saved_foreground;
        _background    = _saved_background;
        _scroll_top    = min(_saved_scroll_top, _rows - 1);
        _scroll_bottom = min(_saved_scroll_bottom, _rows - 1);
    }

    void framebuffer_renderer::enter_alt_screen() {
        if (_alt_screen)
            return;

        _alt_saved_row        = _cursor_row;
        _alt_saved_column     = _cursor_column;
        _alt_saved_foreground = _foreground;
        _alt_saved_background = _background;
        _alt_screen           = true;

        __builtin_memcpy(_saved_cells, _cells, sizeof _cells);

        for (u32 row = 0; row < _rows; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                _cells[row * max_columns + column] = cell{' ', _foreground, _background};
            }
        }

        _scroll_top    = 0;
        _scroll_bottom = _rows - 1;
        _cursor_row    = 0;
        _cursor_column = 0;

        repaint();
    }

    void framebuffer_renderer::leave_alt_screen() {
        if (!_alt_screen)
            return;

        __builtin_memcpy(_cells, _saved_cells, sizeof _cells);

        _alt_screen    = false;
        _cursor_row    = min(_alt_saved_row, _rows - 1);
        _cursor_column = min(_alt_saved_column, _columns - 1);
        _foreground    = _alt_saved_foreground;
        _background    = _alt_saved_background;

        repaint();
    }

    void framebuffer_renderer::repaint() {
        for (u32 row = 0; row < _rows; ++row) {
            for (u32 column = 0; column < _columns; ++column) {
                draw_cell(column, row);
            }
        }
    }

    void framebuffer_renderer::control(u8 byte) {
        const bool pending = _wrap_pending;

        _wrap_pending = false;

        if (byte == '\n') {
            newline();
        }
        else if (byte == '\r') {
            _cursor_column = 0;
        }
        else if (byte == '\b') {
            if (!pending && _cursor_column != 0)
                --_cursor_column;
        }
        else if (byte == '\t') {
            _cursor_column = min((_cursor_column + 8) & ~7u, _columns - 1);
        }
    }

    void framebuffer_renderer::private_mode(bool enabled) {
        for (u32 index = 0; index < _csi_count; ++index) {
            if (_csi_values[index] == 25) {
                _cursor_visible = enabled;
            }
            else if (_csi_values[index] == 47 || _csi_values[index] == 1047 ||
                     _csi_values[index] == 1049) {
                if (enabled)
                    enter_alt_screen();
                else
                    leave_alt_screen();
            }
        }
    }

    void framebuffer_renderer::newline() {
        _cursor_column = 0;
        _wrap_pending  = false;

        index();
    }

    void framebuffer_renderer::put_character(u8 byte) {
        if (_wrap_pending)
            newline();

        if (byte < 0x20)
            byte = '?';

        if (_font->glyph(byte) == nullptr)
            byte = '?';

        _cells[_cursor_row * max_columns + _cursor_column] =
            cell{byte, _foreground, _background};

        draw_cell(_cursor_column, _cursor_row);

        // The cursor stays in the last column until the next character: a
        // following CR must cancel the wrap, not start a new line.
        if (_cursor_column + 1 >= _columns)
            _wrap_pending = true;
        else
            ++_cursor_column;
    }

    u32 framebuffer_renderer::csi_parameter(u32 index, u32 fallback) const {
        if (index >= _csi_count || _csi_values[index] == 0)
            return fallback;

        return _csi_values[index];
    }

    void framebuffer_renderer::csi_final(u8 byte) {
        _wrap_pending = false;

        if (_csi_private && byte != 'h' && byte != 'l')
            return;

        if (byte == 'm') {
            if (_csi_count == 0) {
                reset_attributes();

                return;
            }

            u32 skip = 0;

            for (u32 i = 0; i < _csi_count; ++i) {
                const u32 value = _csi_values[i];

                if (skip != 0) {
                    --skip;

                    continue;
                }

                if (value == 0) {
                    reset_attributes();
                }
                else if (value == 1) {
                    _foreground = static_cast<u8>(_foreground | 8);
                }
                else if (value == 22) {
                    _foreground = static_cast<u8>(_foreground & 7);
                }
                else if (value >= 30 && value <= 37) {
                    _foreground = ansi_colour(value);
                }
                else if (value >= 40 && value <= 47) {
                    _background = ansi_colour(value - 10);
                }
                else if (value >= 90 && value <= 97) {
                    _foreground = ansi_colour(value);
                }
                else if (value >= 100 && value <= 107) {
                    _background = ansi_colour(value - 10);
                }
                else if (value == 39) {
                    _foreground = 7;
                }
                else if (value == 49) {
                    _background = 0;
                }
                else if (value == 38 || value == 48 || value == 58) {
                    // Extended colour: consume its arguments instead of
                    // reading them as attributes (38;5;1 is not bold).
                    const u32 kind = i + 1 < _csi_count ? _csi_values[i + 1] : 0;

                    skip = kind == 5 ? 2 : kind == 2 ? 4 : 1;
                }
            }
        }
        else if (byte == 'J') {
            const u32 mode = csi_parameter(0, 0);
            if (mode == 0) {
                clear_line(_cursor_row, _cursor_column, _columns);

                for (u32 row = _cursor_row + 1; row < _rows; ++row) {
                    clear_line(row, 0, _columns);
                }
            }
            else if (mode == 1) {
                for (u32 row = 0; row < _cursor_row; ++row) {
                    clear_line(row, 0, _columns);
                }

                clear_line(_cursor_row, 0, _cursor_column + 1);
            }
            else if (mode == 2) {
                clear_screen();
            }
        }
        else if (byte == 'K') {
            const u32 mode = csi_parameter(0, 0);
            if (mode == 0)
                clear_line(_cursor_row, _cursor_column, _columns);
            else if (mode == 1)
                clear_line(_cursor_row, 0, _cursor_column + 1);
            else if (mode == 2)
                clear_line(_cursor_row, 0, _columns);
        }
        else if (byte == 'H' || byte == 'f') {
            _cursor_row    = min(csi_parameter(0, 1) - 1, _rows - 1);
            _cursor_column = min(csi_parameter(1, 1) - 1, _columns - 1);
        }
        else if (byte == 'A') {
            _cursor_row -= min(csi_parameter(0, 1), _cursor_row);
        }
        else if (byte == 'B') {
            _cursor_row = min(_cursor_row + csi_parameter(0, 1), _rows - 1);
        }
        else if (byte == 'C') {
            _cursor_column = min(_cursor_column + csi_parameter(0, 1), _columns - 1);
        }
        else if (byte == 'D') {
            _cursor_column -= min(csi_parameter(0, 1), _cursor_column);
        }
        else if (byte == 'G') {
            _cursor_column = min(csi_parameter(0, 1) - 1, _columns - 1);
        }
        else if (byte == 'd') {
            _cursor_row = min(csi_parameter(0, 1) - 1, _rows - 1);
        }
        else if (byte == 'E') {
            _cursor_column = 0;
            _cursor_row    = min(_cursor_row + csi_parameter(0, 1), _rows - 1);
        }
        else if (byte == 'F') {
            _cursor_column = 0;
            _cursor_row -= min(csi_parameter(0, 1), _cursor_row);
        }
        else if (byte == 'X') {
            erase_characters(csi_parameter(0, 1));
        }
        else if (byte == '@') {
            insert_characters(csi_parameter(0, 1));
        }
        else if (byte == 'P') {
            delete_characters(csi_parameter(0, 1));
        }
        else if (byte == 'L') {
            insert_lines(csi_parameter(0, 1));
        }
        else if (byte == 'M') {
            delete_lines(csi_parameter(0, 1));
        }
        else if (byte == 'S') {
            scroll_up(csi_parameter(0, 1));
        }
        else if (byte == 'T') {
            scroll_down(csi_parameter(0, 1));
        }
        else if (byte == 'r') {
            set_scroll_region(csi_parameter(0, 1) - 1, csi_parameter(1, _rows) - 1);
        }
        else if (byte == 's') {
            save_cursor();
        }
        else if (byte == 'u') {
            restore_cursor();
        }
        else if (byte == 'h' || byte == 'l') {
            if (_csi_private)
                private_mode(byte == 'h');
        }
    }

    bool framebuffer_renderer::write_byte(u8 byte) {
        if (!ready())
            return false;

        hide_cursor();

        switch (_escape_state) {
        case escape_state::escape:
            if (byte == '[') {
                _escape_state   = escape_state::csi;
                _csi_count      = 0;
                _csi_value      = 0;
                _csi_have_value = false;
                _csi_private    = false;
            }
            else if (byte == ']') {
                _escape_state = escape_state::osc;
            }
            else if (byte >= 0x20 && byte <= 0x2f) {
                // ESC ( B, ESC ) 0, ESC # 8: an intermediate byte still has
                // a final byte that belongs to the sequence.
                _escape_state = escape_state::escape_intermediate;
            }
            else {
                if (byte == '7') {
                    save_cursor();
                }
                else if (byte == '8') {
                    restore_cursor();
                }
                else if (byte == 'M') {
                    reverse_index();
                }
                else if (byte == 'D') {
                    index();
                }
                else if (byte == 'E') {
                    _cursor_column = 0;

                    index();
                }
                else if (byte == 'c') {
                    reset_attributes();
                    set_scroll_region(0, _rows - 1);
                    clear_screen();
                }

                _escape_state = escape_state::normal;
            }

            break;
        case escape_state::escape_intermediate:
            if (byte >= 0x30 && byte <= 0x7e)
                _escape_state = escape_state::normal;

            break;
        case escape_state::csi:
            if (byte == '?' && _csi_count == 0 && !_csi_have_value) {
                _csi_private = true;
            }
            else if (byte >= '0' && byte <= '9') {
                _csi_value      = min(_csi_value * 10 + byte - '0', 9999u);
                _csi_have_value = true;
            }
            else if (byte == ';' || byte == ':') {
                if (_csi_count < 8)
                    _csi_values[_csi_count++] = _csi_have_value ? _csi_value : 0;

                _csi_value      = 0;
                _csi_have_value = false;
            }
            else if (byte >= 0x40 && byte <= 0x7e) {
                if (_csi_count < 8 && (_csi_have_value || _csi_count != 0))
                    _csi_values[_csi_count++] = _csi_have_value ? _csi_value : 0;

                csi_final(byte);

                _escape_state = escape_state::normal;
            }
            else if (byte >= 0x20 && byte <= 0x3f) {
                // Another parameter or intermediate byte (':', '<', ' ', ...);
                // the final byte still decides the sequence.
            }
            else if (byte < 0x20) {
                // A control inside the sequence is executed and the sequence
                // continues; ESC starts a new one.
                if (byte == 0x1b)
                    _escape_state = escape_state::escape;
                else
                    control(byte);
            }
            else {
                _escape_state = escape_state::normal;
            }

            break;
        case escape_state::osc:
            if (byte == 0x07) {
                _escape_state = escape_state::normal;
            }
            else if (byte == 0x1b) {
                _escape_state = escape_state::osc_escape;
            }

            break;
        case escape_state::osc_escape:
            _escape_state = byte == '\\' ? escape_state::normal : escape_state::osc;

            break;
        case escape_state::normal:
        default:
            if (byte == 0x1b) {
                _utf8_remaining = 0;
                _escape_state   = escape_state::escape;
            }
            else if (byte < 0x20) {
                control(byte);
            }
            else if (byte == 0x7f) {
                // DEL is not printable.
            }
            else if (byte >= 0x80) {
                // One placeholder per UTF-8 sequence instead of one per
                // byte; the font has no Unicode glyphs yet.
                if (_utf8_remaining != 0) {
                    --_utf8_remaining;
                }
                else if (byte >= 0xc0) {
                    if ((byte & 0xe0) == 0xc0)
                        _utf8_remaining = 1;
                    else if ((byte & 0xf0) == 0xe0)
                        _utf8_remaining = 2;
                    else if ((byte & 0xf8) == 0xf0)
                        _utf8_remaining = 3;

                    put_character('?');
                }
            }
            else {
                put_character(byte);
            }

            break;
        }

        show_cursor();

        return true;
    }
} // namespace astia::dev
