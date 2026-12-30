#include <astia/hw/pci.hpp>

#include "support/test.hpp"

#include <cstdint>

namespace {
    struct injection {
        bool     register_failure       = false;
        bool     unregister_failure     = false;
        bool     mask_failure           = false;
        bool     unmask_failure         = false;
        bool     message_failure        = false;
        bool     config16_read_failure  = false;
        bool     config16_write_failure = false;
        bool     config32_read_failure  = false;
        bool     config32_write_failure = false;
        unsigned unregister_count       = 0;
        unsigned enable_write_count     = 0;
        unsigned disable_write_count    = 0;
        unsigned high_address_writes    = 0;
        unsigned mask_writes            = 0;
        uint16_t control                = 0;
        uint16_t data_32                = 0;
        uint16_t data_64                = 0;
        uint32_t address_low            = 0;
        uint32_t address_high           = 0;
        uint32_t mask                   = 0;
        uint32_t message_low            = 0xfee00000u;
        uint32_t message_high           = 0;
        uint32_t message_data           = 48;
    } state;

    astia::hw::pci_device device(bool is_64bit = false, bool per_vector_mask = false) {
        astia::hw::pci_device result{};

        result.bdf                       = {0, 1, 0};
        result.interrupt.present         = true;
        result.interrupt.msix            = false;
        result.interrupt.is_64bit        = is_64bit;
        result.interrupt.per_vector_mask = per_vector_mask;
        result.interrupt.vector_count    = 1;
        result.interrupt.vector_capable  = 1;
        result.interrupt.capability      = 0x50;
        result.interrupt_blocker         = astia::hw::pci_interrupt_blocker::none;

        return result;
    }

    void reset() {
        state = {};
    }

    void noop_interrupt(void*) {}

    void check_released(astia::hw::pci_msi_route& route) {
        ASTIA_CHECK(!route.active());
        ASTIA_CHECK(!route.registered());
        ASTIA_CHECK(state.unregister_count == 1);
        ASTIA_CHECK((state.control & 1u) == 0);
        ASTIA_CHECK(route.release());
    }
} // namespace

namespace astia::arch {
    bool register_interrupt_vector(interrupt_vector_handler, void*,
                                   interrupt_vector& route) {
        if (state.register_failure)
            return false;

        route = {48, 7};

        return true;
    }

    bool unregister_interrupt_vector(interrupt_vector) {
        ++state.unregister_count;

        return !state.unregister_failure;
    }

    bool mask_interrupt_vector(interrupt_vector) {
        return !state.mask_failure;
    }

    bool unmask_interrupt_vector(interrupt_vector) {
        return !state.unmask_failure;
    }

    bool interrupt_vector_message(interrupt_vector, msi_message& message) {
        if (state.message_failure)
            return false;

        message = {state.message_low, state.message_high, state.message_data};

        return true;
    }
} // namespace astia::arch

namespace astia::hw {
    bool pci_config_read16(pci_bdf, u16 offset, u16& value) {
        if (state.config16_read_failure)
            return false;

        if (offset == 0x52) {
            value = state.control;

            return true;
        }

        return false;
    }

    bool pci_config_write16(pci_bdf, u16 offset, u16 value) {
        if (state.config16_write_failure)
            return false;

        if (offset == 0x52) {
            state.control = value;

            if ((value & 1u) != 0)
                ++state.enable_write_count;
            else
                ++state.disable_write_count;

            return true;
        }

        if (offset == 0x58) {
            state.data_32 = value;

            return true;
        }

        if (offset == 0x5c) {
            state.data_64 = value;

            return true;
        }

        return false;
    }

    bool pci_config_read32(pci_bdf, u16 offset, u32& value) {
        if (state.config32_read_failure)
            return false;

        if (offset == 0x5c || offset == 0x60) {
            value = state.mask;

            return true;
        }

        return false;
    }

    bool pci_config_write32(pci_bdf, u16 offset, u32 value) {
        if (state.config32_write_failure)
            return false;

        if (offset == 0x54) {
            state.address_low = value;

            return true;
        }

        if (offset == 0x58) {
            state.address_high = value;

            ++state.high_address_writes;

            return true;
        }

        if (offset == 0x5c || offset == 0x60) {
            state.mask = value;

            ++state.mask_writes;

            return true;
        }

        return false;
    }
} // namespace astia::hw

ASTIA_TEST(msi_register_failure_leaves_no_route) {
    reset();

    state.register_failure = true;

    auto                     pci = device();
    astia::hw::pci_msi_route route;

    ASTIA_CHECK(!route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(!route.active());
    ASTIA_CHECK(state.unregister_count == 0);
    ASTIA_CHECK(state.disable_write_count == 0);
}

ASTIA_TEST(msi_message_failure_unwinds_route) {
    reset();

    state.message_failure = true;

    auto                     pci = device();
    astia::hw::pci_msi_route route;

    ASTIA_CHECK(!route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(!route.active());
    ASTIA_CHECK(!route.registered());
    ASTIA_CHECK(state.unregister_count == 1);
    ASTIA_CHECK(state.control == 0);
}

ASTIA_TEST(msi_32bit_program_enable_unmask_disable_release) {
    reset();

    auto                     pci = device();
    astia::hw::pci_msi_route route;

    ASTIA_CHECK(route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(route.program());
    ASTIA_CHECK(route.programmed());
    ASTIA_CHECK(state.address_low == 0xfee00000u);
    ASTIA_CHECK(state.data_32 == 48);
    ASTIA_CHECK(state.high_address_writes == 0);
    ASTIA_CHECK(state.mask_writes == 0);

    ASTIA_CHECK(route.enable());
    ASTIA_CHECK(route.enabled());
    ASTIA_CHECK((state.control & 1u) != 0);
    ASTIA_CHECK((state.control & 0x70u) == 0);
    ASTIA_CHECK(state.enable_write_count == 1);

    ASTIA_CHECK(route.unmask());
    ASTIA_CHECK(route.disable());
    ASTIA_CHECK((state.control & 1u) == 0);
    ASTIA_CHECK(route.release());
    check_released(route);
    ASTIA_CHECK(state.disable_write_count >= 1);
}

ASTIA_TEST(msi_64bit_per_vector_masking_programs_and_masks_vector) {
    reset();

    state.mask         = 0x2u;
    state.message_low  = 0xfee01000u;
    state.message_high = 0x00000001u;
    state.message_data = 0x43u;

    auto                     pci = device(true, true);
    astia::hw::pci_msi_route route;

    ASTIA_CHECK(route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(route.program());
    ASTIA_CHECK(state.address_low == 0xfee01000u);
    ASTIA_CHECK(state.address_high == 0x00000001u);
    ASTIA_CHECK(state.high_address_writes == 1);
    ASTIA_CHECK(state.data_64 == 0x43u);
    ASTIA_CHECK(state.data_32 == 0);
    ASTIA_CHECK(state.mask == 0x3u);

    ASTIA_CHECK(route.enable());
    ASTIA_CHECK(route.unmask());
    ASTIA_CHECK(state.mask == 0x2u);

    ASTIA_CHECK(route.disable());
    ASTIA_CHECK(state.mask == 0x3u);
    ASTIA_CHECK((state.control & 1u) == 0);

    ASTIA_CHECK(route.release());
    check_released(route);
}

ASTIA_TEST(msi_program_rejects_high_address_on_32bit_capability) {
    reset();

    state.message_high = 0x1;

    auto                     pci = device();
    astia::hw::pci_msi_route route;

    ASTIA_CHECK(route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(!route.program());
    ASTIA_CHECK(state.address_low == 0);
    ASTIA_CHECK(state.data_32 == 0);
    ASTIA_CHECK(route.release());
    check_released(route);
}

ASTIA_TEST(msi_program_disables_live_capability_before_reprogramming) {
    reset();

    state.control = 0x33u;

    auto                     pci = device();
    astia::hw::pci_msi_route route;

    ASTIA_CHECK(route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(route.program());
    ASTIA_CHECK((state.control & 1u) == 0);
    ASTIA_CHECK(state.disable_write_count == 1);

    ASTIA_CHECK(route.enable());
    ASTIA_CHECK(state.control == 0x03u);
    ASTIA_CHECK(state.enable_write_count == 1);

    ASTIA_CHECK(route.release());
    ASTIA_CHECK(state.control == 0x02u);
    check_released(route);
}

ASTIA_TEST(msi_enable_failure_releases_registered_route) {
    reset();

    auto                     pci = device();
    astia::hw::pci_msi_route route;

    ASTIA_CHECK(route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(route.program());

    state.config16_write_failure = true;

    ASTIA_CHECK(!route.enable());

    state.config16_write_failure = false;

    ASTIA_CHECK(route.release());
    check_released(route);
    ASTIA_CHECK(state.disable_write_count == 1);
}

ASTIA_TEST(msi_unmask_failure_disables_global_msi_before_release) {
    reset();

    state.unmask_failure = true;

    auto                     pci = device();
    astia::hw::pci_msi_route route;

    ASTIA_CHECK(route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(route.program());
    ASTIA_CHECK(route.enable());
    ASTIA_CHECK(!route.unmask());
    ASTIA_CHECK(route.release());
    check_released(route);
    ASTIA_CHECK(state.disable_write_count == 1);
}

ASTIA_TEST(msi_unmask_mask_write_failure_disables_before_release) {
    reset();

    auto                     pci = device(false, true);
    astia::hw::pci_msi_route route;

    ASTIA_CHECK(route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(route.program());
    ASTIA_CHECK(route.enable());

    state.config32_write_failure = true;

    ASTIA_CHECK(!route.unmask());

    state.config32_write_failure = false;

    ASTIA_CHECK(route.release());
    check_released(route);
    ASTIA_CHECK(state.mask == 1u);
    ASTIA_CHECK(state.disable_write_count == 1);
}

ASTIA_TEST(msi_disable_restore_preserves_read_only_and_mme_bits) {
    reset();

    state.control = 0x0133u;

    auto pci = device();

    ASTIA_CHECK(astia::hw::pci_disable_msi(pci));
    ASTIA_CHECK(state.control == 0x0132u);
    ASTIA_CHECK(astia::hw::pci_restore_msi(pci, 0x0031u));
    ASTIA_CHECK(state.control == 0x0133u);
}

ASTIA_TEST(msi_route_uses_secondary_capability_when_msix_is_primary) {
    reset();

    auto pci                   = device();

    pci.msi_interrupt          = pci.interrupt;
    pci.interrupt.msix         = true;
    pci.interrupt.capability   = 0x60;
    pci.interrupt.vector_count = 1;
    pci.interrupt_blocker      = astia::hw::pci_interrupt_blocker::msix_table_unmapped;

    astia::hw::pci_msi_route route;

    ASTIA_CHECK(route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(route.program());
    ASTIA_CHECK(route.enable());
    ASTIA_CHECK(state.address_low == 0xfee00000u);
    ASTIA_CHECK(state.data_32 == 48);
    ASTIA_CHECK((state.control & 1u) != 0);

    ASTIA_CHECK(route.release());
    check_released(route);
}

ASTIA_TEST(msi_request_rejects_invalid_primary_descriptor) {
    reset();

    auto pci                   = device();

    pci.interrupt.vector_count = 0;
    pci.interrupt_blocker      = astia::hw::pci_interrupt_blocker::invalid_capability;

    astia::hw::pci_msi_route route;

    ASTIA_CHECK(!route.request(pci, noop_interrupt, nullptr));
    ASTIA_CHECK(!route.active());
    ASTIA_CHECK(state.unregister_count == 0);
}
