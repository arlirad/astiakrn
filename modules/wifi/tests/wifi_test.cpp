#include "hwsim.hpp"
#include "wifi.hpp"

#include <cstdio>

namespace {
    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    bool text_equal(const astia::u8* data, astia::u8 length, const char* text) {
        for (astia::u8 index = 0; index < length; ++index) {
            if (data[index] != static_cast<astia::u8>(text[index]))
                return false;
        }

        return text[length] == '\0';
    }
} // namespace

int main() {
    using namespace astia::wifi;

    device& sim = simulated_device();

    check(register_device(sim), "register the simulated device");
    check(register_device(sim), "registering twice is accepted");
    check(device_count() == 1, "one device registered");
    check(device_at(0) == &sim, "device_at(0) is the simulated device");
    check(device_at(1) == nullptr, "device_at beyond the count is null");

    check(sim.scan(), "scan succeeds");

    bss_info table[bss_max];

    check(sim.scan_results(nullptr, bss_max) == 0, "null output yields no rows");
    check(sim.scan_results(table, 1) == 1, "capacity limits the rows");

    const astia::usz count = sim.scan_results(table, bss_max);

    check(count == 2, "two simulated access points");
    check(text_equal(table[0].ssid, table[0].ssid_length, "astia"), "first ssid");
    check(table[0].cipher == security::open, "first is open");
    check(text_equal(table[1].ssid, table[1].ssid_length, "astia-secure"), "second ssid");
    check(table[1].cipher == security::wpa2_psk, "second is wpa2");

    check(!sim.connected(), "starts disconnected");
    check(!sim.connect("missing", nullptr), "unknown ssid is refused");
    check(!sim.connect("astia-secure", nullptr), "wpa2 without secret is refused");
    check(sim.connect("astia-secure", "secret123"), "wpa2 with secret connects");
    check(sim.connected(), "connected after connect");
    check(sim.disconnect(), "disconnect succeeds");
    check(!sim.connected(), "disconnected after disconnect");

    unregister_device(sim);
    check(device_count() == 0, "registry is empty again");

    return failures == 0 ? 0 : 1;
}
