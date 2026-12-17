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

    astia::u8 station_address[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x20};

    check(!sim.start_ap("", nullptr, 6), "an AP needs an SSID");
    check(!sim.start_ap("astia-ap", nullptr, 0), "an AP needs a channel");
    check(sim.start_ap("astia-ap", "secret123", 6), "the AP starts");
    check(sim.add_station(station_address, 1), "a station is added");
    check(!sim.add_station(station_address, 2), "a duplicate station is refused");
    check(sim.remove_station(station_address), "the station is removed");
    check(!sim.remove_station(station_address), "an unknown station is refused");

    for (astia::usz index = 0; index < 8; ++index) {
        station_address[5] = static_cast<astia::u8>(0x20 + index);

        check(sim.add_station(station_address, static_cast<astia::u8>(index + 1)),
              "stations fill up");
    }

    station_address[5] = 0x40;

    check(!sim.add_station(station_address, 9), "station capacity is enforced");
    check(sim.stop_ap(), "the AP stops");

    check(sim.start_ap("astia-ap", "secret123", 6), "the AP restarts");
    check(sim.scan(), "scan with an AP");
    check(sim.scan_results(table, bss_max) == 3, "the active AP is advertised");
    check(text_equal(table[2].ssid, table[2].ssid_length, "astia-ap"), "AP ssid");
    check(table[2].cipher == security::wpa2_psk, "the AP is wpa2");
    check(!sim.connect("astia-ap", "wrong-secret"), "a wrong AP secret is refused");
    check(sim.connect("astia-ap", "secret123"), "a station associates with the AP");
    check(sim.connected(), "associated after connect");
    check(sim.disconnect(), "the station disassociates");
    check(sim.connect("astia-ap", "secret123"), "a second station associates");
    check(sim.disconnect(), "the second station disassociates");
    check(sim.stop_ap(), "the AP stops after association");
    check(!sim.add_station(station_address, 1), "no stations without an AP");

    unregister_device(sim);
    check(device_count() == 0, "registry is empty again");

    return failures == 0 ? 0 : 1;
}
