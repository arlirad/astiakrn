#include "chip.hpp"
#include "registers.hpp"

#include <cstdio>

namespace {
    using astia::rtl8188cu::chip_kind;
    using astia::rtl8188cu::chip_name;
    using astia::rtl8188cu::chip_version;
    using astia::rtl8188cu::decode_chip_version;

    using astia::rtl8188cu::chip_ver_rtl_mask;
    using astia::rtl8188cu::trp_vaux_en;
    using astia::rtl8188cu::type_id;
    using astia::rtl8188cu::vendor_id_bit;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }
} // namespace

int main() {
    // Production 1T1R die: the tablet's module.
    {
        const chip_version value = decode_chip_version(0, 0);

        check(value.kind == chip_kind::rtl8188cu, "8188cu kind");
        check(value.valid(), "8188cu valid");
        check(!value.is_92c(), "8188cu not 92c");
        check(!value.test_chip, "8188cu production");
        check(!value.umc, "8188cu tsmc");
        check(!value.one_tx_two_rx, "8188cu 1t1r");
    }

    // 2T2R die with the TYPE_ID strap.
    {
        const chip_version value = decode_chip_version(type_id, 0);

        check(value.kind == chip_kind::rtl8192cu, "8192cu kind");
        check(value.is_92c(), "8192cu is 92c");
    }

    // Bonding strap says 1T2R.
    {
        const chip_version value = decode_chip_version(type_id, 1u << 22);

        check(value.kind == chip_kind::rtl8192cu, "1t2r kind");
        check(value.one_tx_two_rx, "1t2r bonding");
    }

    // UMC part with a nonzero chip version is a B-cut.
    {
        const chip_version value =
            decode_chip_version(vendor_id_bit | chip_ver_rtl_mask, 0);

        check(value.umc, "umc");
        check(value.b_cut, "umc b-cut");
    }

    // UMC part with a zero chip version is an A-cut.
    {
        const chip_version value = decode_chip_version(vendor_id_bit, 0);

        check(value.umc, "umc a-cut flag");
        check(!value.b_cut, "umc a-cut");
    }

    // Test chip straps override the production decoding.
    {
        const chip_version value = decode_chip_version(trp_vaux_en | type_id, 0);

        check(value.test_chip, "test chip");
        check(value.is_92c(), "test 92c");
        check(chip_name(value)[0] == 't', "test chip name");
    }

    // Chip names stay distinct per family.
    {
        const chip_version one = decode_chip_version(0, 0);
        const chip_version two = decode_chip_version(type_id, 0);

        check(chip_name(one)[0] == '8', "8188cu name");
        check(chip_name(two)[0] == '8', "8192cu name");
    }

    if (failures != 0) {
        std::printf("%d chip test(s) failed\n", failures);

        return 1;
    }

    std::printf("PASS chip_unit\n");

    return 0;
}
