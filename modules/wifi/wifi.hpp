#pragma once

#include <astia/common.hpp>

namespace astia::wifi {
    inline constexpr usz ssid_max    = 32;
    inline constexpr usz bssid_bytes = 6;
    inline constexpr usz device_max  = 4;
    inline constexpr usz bss_max     = 32;

    enum class security : u8 {
        open     = 0,
        wpa2_psk = 1,
    };

    /// One access point as reported by a scan.
    struct bss_info {
        u8       bssid[bssid_bytes]{};
        u8       ssid[ssid_max]{};
        u8       ssid_length = 0;
        u16      channel     = 0;
        i16      signal      = 0;
        security cipher      = security::open;
    };

    /// A radio interface.  Drivers implement it; the core owns the registry.
    /// This is the control plane only: data frames go through net::link.
    class device {
        public:
        virtual ~device() = default;

        virtual const char* name() const = 0;

        /// Start a scan.  Results are read with scan_results once it runs.
        virtual bool scan() = 0;

        /// Copy up to `capacity` results; returns the number written.
        virtual usz scan_results(bss_info* out, usz capacity) = 0;

        /// Associate with `ssid`.  `passphrase` may be null for open networks.
        virtual bool connect(const char* ssid, const char* passphrase) = 0;

        virtual bool disconnect()      = 0;
        virtual bool connected() const = 0;

        /// Install a pairwise or group key negotiated by the supplicant.
        virtual bool set_key(u8 kind, const u8* key, usz length) {
            (void) kind;
            (void) key;
            (void) length;

            return false;
        }

        /// Deliver an EAPOL frame from the supplicant.  Drivers without a
        /// supplicant exchange reject it.
        virtual bool eapol(const u8* frame, usz length) {
            (void) frame;
            (void) length;

            return false;
        }

        /// Access-point mode.  Drivers without AP support reject it.
        virtual bool start_ap(const char* ssid, const char* passphrase, u16 channel) {
            (void) ssid;
            (void) passphrase;
            (void) channel;

            return false;
        }

        virtual bool stop_ap() {
            return false;
        }

        virtual bool add_station(const u8* address, u8 aid) {
            (void) address;
            (void) aid;

            return false;
        }

        virtual bool remove_station(const u8* address) {
            (void) address;

            return false;
        }

        /// Send an EAPOL frame from the AP to `address` (a station).
        virtual bool ap_eapol(const u8* address, const u8* frame, usz length) {
            (void) address;
            (void) frame;
            (void) length;

            return false;
        }
    };

    bool    register_device(device& value);
    void    unregister_device(device& value);
    usz     device_count();
    device* device_at(usz index);
} // namespace astia::wifi
