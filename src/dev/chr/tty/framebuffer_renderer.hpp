#pragma once

#include <astia/common.hpp>
#include <astia/gfx/device.hpp>

#include "psf_font.hpp"

namespace astia::dev {
    class framebuffer_renderer {
        public:
        bool attach(const gfx::canvas& canvas, const psf_font& font, u32 visible_height,
                    u32 ring_rows = 0);
        /// Point at a new canvas without touching the cell grid, cursor or
        /// escape state.  Used when the display is handed to a userspace
        /// master: the renderer keeps parsing output into its cells.
        bool rebind(const gfx::canvas& canvas);
        void detach();

        using pan_callback = void (*)(void* context, usz offset);

        /// Called after a scroll with the new aperture offset when the
        /// renderer owns a ring. Linear mode never calls it.
        void set_pan(pan_callback callback, void* context) {
            _pan         = callback;
            _pan_context = context;
        }

        bool write_byte(u8 byte);

        /// Whether this renderer owns the visible screen.  A hidden renderer
        /// keeps its cell grid up to date but writes no pixels; showing it
        /// repaints the whole screen from the grid.
        void set_visible(bool visible);

        bool visible() const {
            return _visible;
        }

        bool ready() const {
            return _pixels != nullptr;
        }

        u32 columns() const {
            return _columns;
        }

        u32 rows() const {
            return _rows;
        }

        u32 cursor_column() const {
            return _cursor_column;
        }

        u32 cursor_row() const {
            return _cursor_row;
        }

        u8 foreground() const {
            return _foreground;
        }

        u8 background() const {
            return _background;
        }

        static constexpr u32 max_columns = 256;
        static constexpr u32 max_rows    = 128;

        private:
        struct cell {
            u8 character  = ' ';
            u8 foreground = 7;
            u8 background = 0;
        };

        enum class escape_state : u8 {
            normal,
            escape,
            escape_intermediate,
            csi,
            osc,
            osc_escape,
        };

        bool valid_canvas(const gfx::canvas& canvas, u32 visible_height) const;
        void clear_screen();
        void clear_line(u32 row, u32 first, u32 last);
        void draw_cell(u32 column, u32 row);
        void hide_cursor();
        void show_cursor();
        void put_character(u8 byte);
        void newline();
        void index();
        void reverse_index();
        void scroll();
        void scroll_up(u32 count);
        void scroll_down(u32 count);
        void insert_lines(u32 count);
        void delete_lines(u32 count);
        void insert_characters(u32 count);
        void delete_characters(u32 count);
        void erase_characters(u32 count);
        void set_scroll_region(u32 top, u32 bottom);
        void save_cursor();
        void restore_cursor();
        void enter_alt_screen();
        void leave_alt_screen();
        void repaint();
        void control(u8 byte);
        void private_mode(bool enabled);
        void copy_pixel_rows(u32 destination_y, u32 source_y, u32 rows);
        void fill_pixel_rows(u32 first_y, u32 rows);
        void csi_final(u8 byte);
        void reset_attributes();
        u32  csi_parameter(u32 index, u32 fallback) const;
        u32  colour(u8 index) const;
        void pixel(u32 x, u32 y, u32 colour) const;
        u32  ring_row(u32 row) const;
        usz  row_offset(u32 row) const;
        void fill_row(u32 physical_row);
        void reset_cells();

        volatile u8*    _pixels = nullptr;
        gfx::canvas     _canvas{};
        const psf_font* _font                 = nullptr;
        u32             _columns              = 0;
        u32             _rows                 = 0;
        u32             _cursor_column        = 0;
        u32             _cursor_row           = 0;
        u32             _ring_rows            = 0;
        u32             _scroll_base          = 0;
        usz             _row_bytes            = 0;
        pan_callback    _pan                  = nullptr;
        void*           _pan_context          = nullptr;
        u8              _foreground           = 7;
        u8              _background           = 0;
        bool            _cursor_drawn         = false;
        bool            _wrap_pending         = false;
        bool            _visible              = true;
        bool            _cursor_visible       = true;
        u32             _scroll_top           = 0;
        u32             _scroll_bottom        = 0;
        bool            _alt_screen           = false;
        u32             _saved_row            = 0;
        u32             _saved_column         = 0;
        u8              _saved_foreground     = 7;
        u8              _saved_background     = 0;
        u32             _saved_scroll_top     = 0;
        u32             _saved_scroll_bottom  = 0;
        u32             _alt_saved_row        = 0;
        u32             _alt_saved_column     = 0;
        u8              _alt_saved_foreground = 7;
        u8              _alt_saved_background = 0;
        u8              _utf8_remaining       = 0;
        cell            _saved_cells[max_columns * max_rows]{};
        escape_state    _escape_state = escape_state::normal;
        bool            _csi_private  = false;
        u32             _csi_values[8]{};
        u32             _csi_count      = 0;
        u32             _csi_value      = 0;
        bool            _csi_have_value = false;
        cell            _cells[max_columns * max_rows]{};
    };
} // namespace astia::dev
