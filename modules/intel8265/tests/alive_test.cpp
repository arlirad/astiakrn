#include "alive.hpp"

#include <cstdio>

namespace {
    using astia::span;
    using astia::u8;
    using astia::usz;
    using namespace astia::intel8265;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    void test_parse() {
        u8 payload[52]{};

        payload[0]  = 0xfe;
        payload[1]  = 0xca;
        payload[4]  = 36;
        payload[8]  = 0x44;
        payload[9]  = 0xe8;
        payload[10] = 0xc8;
        payload[20] = 0x6c;
        payload[21] = 0x3a;
        payload[22] = 0x81;
        payload[24] = 0x34;
        payload[40] = 0x80;
        payload[41] = 0x70;
        payload[42] = 0x81;

        alive_data data;

        check(parse_alive(span<const u8>(payload, sizeof payload), data),
              "alive payload parses");
        check(data.status == alive_status_ok, "status is decoded");
        check(data.lmac_major == 36, "LMAC major is decoded");
        check(data.lmac_minor == 0xc8e844, "LMAC minor is decoded");
        check(data.error_event_table == 0x813a6c, "error table is decoded");
        check(data.log_event_table == 0x34, "log table is decoded");
        check(data.scd_base == 0x817080, "SCD base is decoded");
    }

    void test_short() {
        const u8 payload[10]{};

        alive_data data;

        check(!parse_alive(span<const u8>(payload, sizeof payload), data),
              "a short alive payload is rejected");
    }
} // namespace

int main() {
    test_parse();
    test_short();

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);

        return 1;
    }

    std::printf("alive: all checks passed\n");

    return 0;
}
