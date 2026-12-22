#include "loader.hpp"

#include "registers.hpp"

namespace astia::rtl8188cu {
    const char* loader_error_name(loader_error value) {
        switch (value) {
        case loader_error::none:
            return "none";
        case loader_error::enable_failed:
            return "enable-failed";
        case loader_error::write_failed:
            return "write-failed";
        case loader_error::checksum_timeout:
            return "checksum-timeout";
        case loader_error::ready_timeout:
            return "ready-timeout";
        }

        return "unknown";
    }

    bool firmware_loader::enable(bool on) {
        u32 value = 0;

        if (!read32(_io, reg_mcufwdl, value))
            return false;

        value = on ? value | mcufwdl_en : value & ~mcufwdl_en;

        return write32(_io, reg_mcufwdl, value);
    }

    bool firmware_loader::write_pages(const firmware_image& image) {
        const usz pages = firmware_page_count(image);

        for (usz page = 0; page < pages; ++page) {
            // REG_MCUFWDL bits 2:0 select the destination MCU page; the data
            // then streams to the fixed start address.
            u8 select = 0;

            if (!read8(_io, reg_mcufwdl + 2, select))
                return false;

            select = static_cast<u8>((select & 0xf8u) | (page & 0x07u));

            if (!write8(_io, reg_mcufwdl + 2, select))
                return false;

            const span<const u8> chunk = firmware_page(image, page);

            if (!_io.write(fw_start_address, chunk.data(), chunk.size()))
                return false;
        }

        return true;
    }

    bool firmware_loader::wait_checksum() {
        for (u32 spin = 0; spin < fw_polling_timeout; ++spin) {
            u32 value = 0;

            if (!read32(_io, reg_mcufwdl, value))
                return false;

            if ((value & fwdl_chksum_rpt) != 0)
                return true;
        }

        return false;
    }

    bool firmware_loader::start_mcu() {
        u32 value = 0;

        if (!read32(_io, reg_mcufwdl, value))
            return false;

        value |= mcufwdl_rdy;
        value &= ~wintini_rdy;

        if (!write32(_io, reg_mcufwdl, value))
            return false;

        for (u32 spin = 0; spin < fw_polling_timeout; ++spin) {
            if (!read32(_io, reg_mcufwdl, value))
                return false;

            if ((value & wintini_rdy) != 0)
                return true;

            _wait.milliseconds(fw_polling_delay_ms);
        }

        return false;
    }

    bool firmware_loader::download(const firmware_image& image, loader_error& error) {
        error = loader_error::none;

        if (!image.valid()) {
            error = loader_error::write_failed;

            return false;
        }

        if (!enable(true)) {
            error = loader_error::enable_failed;

            return false;
        }

        if (!write_pages(image)) {
            (void) enable(false);

            error = loader_error::write_failed;

            return false;
        }

        if (!enable(false)) {
            error = loader_error::enable_failed;

            return false;
        }

        if (!wait_checksum()) {
            error = loader_error::checksum_timeout;

            return false;
        }

        if (!start_mcu()) {
            error = loader_error::ready_timeout;

            return false;
        }

        return true;
    }
} // namespace astia::rtl8188cu
