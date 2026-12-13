#include "hwsim.hpp"

namespace astia::wifi {
    namespace {
        constexpr usz simulated_bss_count = 2;

        struct simulated_bss {
            const char* ssid;
            u16         channel;
            i16         signal;
            security    cipher;
        };

        constexpr simulated_bss simulated_bss_table[simulated_bss_count] = {
            {"astia", 1, -40, security::open},
            {"astia-secure", 6, -55, security::wpa2_psk},
        };

        usz text_length(const char* text) {
            if (text == nullptr)
                return 0;

            usz length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            return length;
        }

        bool text_equal(const char* left, const char* right) {
            if (left == nullptr || right == nullptr)
                return false;

            while (*left != '\0' && *left == *right) {
                ++left;
                ++right;
            }

            return *left == *right;
        }

        class simulated final : public device {
            public:
            const char* name() const override {
                return "hwsim";
            }

            bool scan() override {
                scanned_ = true;

                return true;
            }

            usz scan_results(bss_info* out, usz capacity) override {
                if (!scanned_ || out == nullptr)
                    return 0;

                const usz count =
                    capacity < simulated_bss_count ? capacity : simulated_bss_count;

                for (usz index = 0; index < count; ++index) {
                    const simulated_bss& source = simulated_bss_table[index];

                    bss_info& info = out[index];

                    info          = {};
                    info.bssid[0] = 0x02;
                    info.bssid[5] = static_cast<u8>(index + 1);
                    info.channel  = source.channel;
                    info.signal   = source.signal;
                    info.cipher   = source.cipher;

                    const usz length = text_length(source.ssid);

                    info.ssid_length = static_cast<u8>(length);

                    for (usz byte = 0; byte < length && byte < ssid_max; ++byte) {
                        info.ssid[byte] = static_cast<u8>(source.ssid[byte]);
                    }
                }

                return count;
            }

            bool connect(const char* ssid, const char* passphrase) override {
                for (const simulated_bss& entry : simulated_bss_table) {
                    if (!text_equal(ssid, entry.ssid))
                        continue;

                    if (entry.cipher == security::wpa2_psk &&
                        (passphrase == nullptr || passphrase[0] == '\0'))
                        return false;

                    connected_ = true;

                    return true;
                }

                return false;
            }

            bool disconnect() override {
                connected_ = false;

                return true;
            }

            bool connected() const override {
                return connected_;
            }

            private:
            bool connected_ = false;
            bool scanned_   = false;
        };

        constinit simulated simulated_instance;
    } // namespace

    device& simulated_device() {
        return simulated_instance;
    }
} // namespace astia::wifi
