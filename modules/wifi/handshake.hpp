#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::wifi {
    inline constexpr usz snonce_bytes    = 32;
    inline constexpr usz gtk_max_bytes   = 32;
    inline constexpr usz eapol_frame_max = 512;

    enum class handshake_step : u8 {
        idle,
        message_2_ready,
        message_4_ready,
        complete,
        failed,
    };

    /// Supplicant side of the WPA2-PSK four-way handshake.
    ///
    /// Message 1 carries the AP nonce and derives the PTK; message 2 answers
    /// with our nonce and MIC.  Message 3 delivers the wrapped GTK; message 4
    /// acknowledges it.
    class handshake {
        public:
        /// `pmk` comes from derive_pmk, `sta` is our address, `bssid` the AP's
        /// and `snonce` our fresh random nonce.
        void begin(const u8 pmk[32], span<const u8> sta, span<const u8> bssid,
                   const u8 snonce[snonce_bytes]);

        /// Feed one EAPOL-Key frame.  Returns the length of the reply written
        /// to `reply` (0 when the frame produced none).
        usz receive(span<const u8> frame, u8* reply, usz capacity);

        handshake_step step() const {
            return _step;
        }

        const u8* ptk() const {
            return _ptk;
        }

        /// The group key from message 3, once the handshake completed.
        span<const u8> gtk() const {
            return span<const u8>(_gtk, _gtk_length);
        }

        private:
        u8             _pmk[32]{};
        u8             _sta[6]{};
        u8             _bssid[6]{};
        u8             _snonce[snonce_bytes]{};
        u8             _ptk[48]{};
        u8             _replay[8]{};
        u8             _gtk[gtk_max_bytes]{};
        usz            _gtk_length = 0;
        handshake_step _step       = handshake_step::idle;
    };
} // namespace astia::wifi
