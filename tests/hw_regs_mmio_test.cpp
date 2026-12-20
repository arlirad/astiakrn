#include <astia/core/endian.hpp>
#include <astia/hw/regs.hpp>

#include "support/test.hpp"

// A volatile MMIO register access must be ONE wide access, never a byte
// sequence: devices treat the register as a unit and silently ignore
// byte-wide accesses (the rtl8139 drops them - RX never armed).  This pins
// both the endian wrapper and the reg_ref proxy the drivers use.
namespace {
    using namespace astia;

    struct probe_map : hw::regs {
        using hw::regs::regs;

        static constexpr hw::reg<0x00, core::le<u32>> value32{};
        static constexpr hw::reg<0x08, core::le<u16>> value16{};
    };

    // A fake register window: 4 KiB aligned so offsets cannot alias.
    alignas(4096) u8 window[4096]{};

    ASTIA_TEST(mmio_endian_store_is_wide) {
        auto* base = reinterpret_cast<volatile u8*>(window);

        auto& word = *reinterpret_cast<volatile core::le<u32>*>(base);

        word = 0x12345678u;

        ASTIA_CHECK(reinterpret_cast<u32*>(window)[0] == 0x12345678u);
        ASTIA_CHECK(static_cast<u32>(word) == 0x12345678u);

        auto& half = *reinterpret_cast<volatile core::le<u16>*>(base + 8);

        half = 0xbeefu;

        ASTIA_CHECK(reinterpret_cast<u16*>(window + 8)[0] == 0xbeefu);
    }

    ASTIA_TEST(mmio_reg_ref_store_is_wide) {
        probe_map registers{window};

        registers.ref(probe_map::value32) = 0x0badf00du;

        ASTIA_CHECK(reinterpret_cast<u32*>(window)[0] == 0x0badf00du);
        ASTIA_CHECK(static_cast<u32>(registers.ref(probe_map::value32)) == 0x0badf00du);

        registers.ref(probe_map::value16) = 0x1234u;

        ASTIA_CHECK(reinterpret_cast<u16*>(window + 8)[0] == 0x1234u);
    }
} // namespace
