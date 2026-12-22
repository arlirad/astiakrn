#pragma once

#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/dev/usb_acm.hpp>
#include <astia/fs.hpp>

#include "../tty.hpp"

// The tty half of the USB CDC-ACM bridge.  The transport module moves bytes
// between the MUSB endpoints and this object: host data goes through
// input() into the line discipline, and what the discipline writes is pulled
// back out of the output ring by output().
namespace astia::dev {
    class usb_acm final : public tty {
        public:
        constexpr explicit usb_acm(const char* name) : tty(name, dv_char) {}

        u32  input_space();
        u32  input(const u8* data, u32 length);
        u32  output(u8* data, u32 capacity);
        bool output_pending();
        void output_done();
        void bind_ready_file(fs::file* file);
        void bind_wake(usb_acm_wake wake, void* context);

        protected:
        bool tty_putc(u8 byte) override;
        bool tty_output_ready() const override;
        void tty_ready() override;
        void tty_input_space() override;
        void tty_flush_output() override;
        long tty_speed(speed_t speed) override;

        private:
        static constexpr u32 tx_capacity_bytes = 4096;
        static constexpr u32 tx_mask           = tx_capacity_bytes - 1;

        mutable core::spinlock _tx_lock;
        u8                     _tx[tx_capacity_bytes]{};
        alignas(cache_line_bytes) u32 _tx_head = 0;
        alignas(cache_line_bytes) u32 _tx_tail = 0;
        fs::file*    _ready_file               = nullptr;
        usb_acm_wake _wake                     = nullptr;
        void*        _wake_context             = nullptr;
    };

    usb_acm& usb_acm_terminal();
} // namespace astia::dev
