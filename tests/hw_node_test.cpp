#include <astia/hw/driver.hpp>
#include <astia/hw/node.hpp>
#include <astia/hw/usb.hpp>

#include "support/test.hpp"

#include <cstring>

ASTIA_TEST(hw_node_names_parents_and_siblings) {
    astia::hw::bus core{"core", astia::hw::bus_kind::core};
    astia::hw::bus pci{"pci", astia::hw::bus_kind::pci};
    astia::hw::bus usb{"usb0", astia::hw::bus_kind::usb};

    ASTIA_CHECK(std::strcmp(core.name(), "core") == 0);
    ASTIA_CHECK(core.is_bus());
    ASTIA_CHECK(core.kind() == astia::hw::bus_kind::core);
    ASTIA_CHECK(pci.kind() == astia::hw::bus_kind::pci);
    ASTIA_CHECK(usb.kind() == astia::hw::bus_kind::usb);

    ASTIA_CHECK(core.add_child(pci));
    ASTIA_CHECK(core.add_child(usb));
    ASTIA_CHECK(pci.parent() == &core);
    ASTIA_CHECK(usb.parent() == &core);
    ASTIA_CHECK(core.child_count() == 2);
    ASTIA_CHECK(core.child(0) == &pci);
    ASTIA_CHECK(core.child(1) == &usb);
    ASTIA_CHECK(core.child(2) == nullptr);
}

ASTIA_TEST(hw_device_can_own_a_child_bus) {
    astia::hw::bus core{"core", astia::hw::bus_kind::core};
    astia::hw::bus pci{"pci", astia::hw::bus_kind::pci};

    class controller final : public astia::hw::device {
        public:
        controller() : device("controller") {}

        astia::hw::bus_kind bus() const override {
            return astia::hw::bus_kind::pci;
        }

        bool equals(const astia::hw::device& other) const override {
            return this == &other;
        }
    } host;

    astia::hw::bus usb{"usb0", astia::hw::bus_kind::usb};

    ASTIA_CHECK(core.add_child(pci));
    ASTIA_CHECK(pci.add_child(host));
    ASTIA_CHECK(host.add_child(usb));

    ASTIA_CHECK(host.parent() == &pci);
    ASTIA_CHECK(usb.parent() == &host);
    ASTIA_CHECK(usb.parent()->parent() == &pci);
    ASTIA_CHECK(usb.parent()->parent()->parent() == &core);
    ASTIA_CHECK(std::strcmp(host.name(), "controller") == 0);
}

ASTIA_TEST(hw_node_rejects_cycles_and_a_second_parent) {
    astia::hw::bus core{"core", astia::hw::bus_kind::core};
    astia::hw::bus pci{"pci", astia::hw::bus_kind::pci};
    astia::hw::bus usb{"usb0", astia::hw::bus_kind::usb};

    ASTIA_CHECK(core.add_child(pci));
    ASTIA_CHECK(pci.add_child(usb));

    ASTIA_CHECK(!pci.add_child(core));
    ASTIA_CHECK(!core.add_child(core));
    ASTIA_CHECK(!usb.add_child(pci));
    ASTIA_CHECK(!core.add_child(usb));
    ASTIA_CHECK(usb.parent() == &pci);
}

ASTIA_TEST(hw_node_detach_unlinks_both_directions) {
    astia::hw::bus core{"core", astia::hw::bus_kind::core};
    astia::hw::bus pci{"pci", astia::hw::bus_kind::pci};
    astia::hw::bus usb{"usb0", astia::hw::bus_kind::usb};

    ASTIA_CHECK(core.add_child(pci));
    ASTIA_CHECK(core.add_child(usb));

    pci.detach();

    ASTIA_CHECK(pci.parent() == nullptr);
    ASTIA_CHECK(core.child_count() == 1);
    ASTIA_CHECK(core.child(0) == &usb);

    ASTIA_CHECK(core.remove_child(usb));
    ASTIA_CHECK(!core.remove_child(usb));
    ASTIA_CHECK(usb.parent() == nullptr);
    ASTIA_CHECK(core.child_count() == 0);
}

ASTIA_TEST(hw_usb_bus_is_the_shared_usb_node) {
    ASTIA_CHECK(std::strcmp(astia::hw::usb_bus().name(), "usb") == 0);
    ASTIA_CHECK(astia::hw::usb_bus().kind() == astia::hw::bus_kind::usb);
    ASTIA_CHECK(astia::hw::usb_bus().parent() == &astia::hw::core_bus());
}

ASTIA_TEST(hw_usb_device_attaches_to_the_usb_bus) {
    astia::hw::usb_device keyboard{"usb:keyboard", 7};

    ASTIA_CHECK(keyboard.bus() == astia::hw::bus_kind::usb);
    ASTIA_CHECK(keyboard.identity() == 7);
    ASTIA_CHECK(astia::hw::usb_bus().add_child(keyboard));
    ASTIA_CHECK(keyboard.parent() == &astia::hw::usb_bus());
    ASTIA_CHECK(astia::hw::usb_bus().child_count() != 0);

    keyboard.detach();

    ASTIA_CHECK(keyboard.parent() == nullptr);
}

ASTIA_TEST(hw_core_bus_is_the_named_root) {
    ASTIA_CHECK(std::strcmp(astia::hw::core_bus().name(), "core") == 0);
    ASTIA_CHECK(astia::hw::core_bus().kind() == astia::hw::bus_kind::core);
    ASTIA_CHECK(astia::hw::core_bus().parent() == nullptr);
}
