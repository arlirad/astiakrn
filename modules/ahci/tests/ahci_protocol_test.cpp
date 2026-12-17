#include "../ahci_protocol.hpp"

#include <cassert>
#include <cstdint>

int main() {
    using namespace astia::ahci;

    static_assert(sizeof(command_header) == 32);
    static_assert(sizeof(received_fis) == 256);
    static_assert(sizeof(command_table) == 384);

    assert(port_offset(0, port_clb) == 0x100);
    assert(port_offset(3, port_ci) == 0x2b8);
    assert((ghc_ae & (1u << 31)) != 0);
    assert((ghc_ie & (1u << 1)) != 0);
    assert((port_cmd_st & port_cmd_fre) == 0);
    assert(sata_device_signature == 0x00000101);

    std::uint16_t identify[256]{};

    identify[100] = 0x5678;
    identify[101] = 0x1234;
    identify[102] = 0x0000;
    identify[103] = 0x0001;
    identify[83]  = (1u << 10) | 0x4000u;

    identify_geometry geometry{};

    assert(identify_geometry_of(identify, geometry));
    assert(geometry.sectors == 0x0001000012345678ULL);
    assert(geometry.sector_size == 512);

    for (unsigned index = 0; index < 10; ++index) {
        identify[10 + index] = static_cast<std::uint16_t>(('A' << 8) | '0');
    }

    char serial[21]{};

    identify_serial_of(identify, serial);
    assert(serial[0] == 'A' && serial[1] == '0' && serial[18] == 'A' &&
           serial[19] == '0' && serial[20] == '\0');

    identify[106] = (1u << 14) | (1u << 12);
    identify[117] = 256;
    identify[118] = 0;

    assert(identify_geometry_of(identify, geometry));
    assert(geometry.sector_size == 512);

    identify[100] = 0;
    identify[101] = 0;
    identify[102] = 0;
    identify[103] = 0;
    identify[60]  = 0x1000;
    identify[61]  = 0;

    assert(identify_geometry_of(identify, geometry));
    assert(geometry.sectors == 0x1000);

    identify[83]  = 0;
    identify[100] = 0xffff;

    assert(identify_geometry_of(identify, geometry));
    assert(geometry.sectors == 0x1000);

    return 0;
}
