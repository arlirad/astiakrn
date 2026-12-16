#pragma once

#include <astia/common.hpp>

// Polled pseries console.  The bring-up stage writes through the PAPR
// virtual terminal (H_PUT_TERM_CHAR) that SLOF exposes at /vdevice/vty.
namespace astia::plat::pseries {
    class console {
        public:
        explicit console(u64 termno = 0) : termno_(termno) {}

        void write(const char* text) const;
        void write_line(const char* text) const;
        void write_hex(u64 value, u32 digits) const;

        u64 termno() const {
            return termno_;
        }

        private:
        u64 termno_ = 0;
    };
} // namespace astia::plat::pseries
