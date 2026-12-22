#include "chip.hpp"

#include "registers.hpp"

namespace astia::rtl8188cu {
    chip_version decode_chip_version(u32 sys_cfg, u32 hpon_fsm) {
        chip_version version{};

        // The two chip families share the die: TYPE_ID straps 2T2R vs 1T1R.
        version.kind =
            (sys_cfg & type_id) != 0 ? chip_kind::rtl8192cu : chip_kind::rtl8188cu;

        if ((sys_cfg & trp_vaux_en) != 0) {
            // Test chip: the production straps below are not meaningful.
            version.test_chip = true;

            return version;
        }

        version.umc = (sys_cfg & vendor_id_bit) != 0;

        if (version.umc)
            version.b_cut = (sys_cfg & chip_ver_rtl_mask) != 0;

        if (version.is_92c())
            version.one_tx_two_rx = ((hpon_fsm >> 22) & 0x3u) == 1;

        return version;
    }

    const char* chip_name(const chip_version& value) {
        if (value.test_chip)
            return value.is_92c() ? "test-8192cu" : "test-8188cu";

        if (value.kind == chip_kind::rtl8192cu)
            return value.one_tx_two_rx ? "8192cu-1t2r" : "8192cu";

        if (value.kind == chip_kind::rtl8188cu)
            return "8188cu";

        return "unknown";
    }
} // namespace astia::rtl8188cu
