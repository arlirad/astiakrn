# Wi-Fi control-plane module.

set(ASTIA_WIFI_SOURCES
        core.cpp
        hwsim.cpp
        netlink.cpp
        wpa2.cpp
        aes.cpp
        eapol.cpp
        handshake.cpp
        ${CMAKE_SOURCE_DIR}/modules/intel8265/transport.cpp
        ${CMAKE_SOURCE_DIR}/modules/intel8265/firmware_loader.cpp
        ${CMAKE_SOURCE_DIR}/modules/intel8265/firmware.cpp
        ${CMAKE_SOURCE_DIR}/modules/intel8265/alive.cpp
        ${CMAKE_SOURCE_DIR}/modules/intel8265/mvm.cpp
        ${CMAKE_SOURCE_DIR}/modules/intel8265/rx.cpp
        ${CMAKE_SOURCE_DIR}/modules/intel8265/tx.cpp
        rtl8188cu/chip.cpp
        rtl8188cu/efuse.cpp
        rtl8188cu/firmware.cpp
        rtl8188cu/mac_init.cpp
        rtl8188cu/phy_init.cpp
        rtl8188cu/transport.cpp
        rtl8188cu/usb_data.cpp
        rtl8188cu/loader.cpp
        rtl8188cu/driver.cpp
        module_main.cpp)

set(ASTIA_WIFI_LOCAL_HEADERS
        ${CMAKE_CURRENT_SOURCE_DIR}/wifi.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/hwsim.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/netlink.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../intel8265/driver.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/registers.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/chip.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/efuse.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/firmware.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/mac_init.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/phy_init.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/phy_tables.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/transport.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/usb_data.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/loader.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/driver.hpp)

set(ASTIA_WIFI_ABI_HEADERS
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/api/errno.h
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/api/wifi.h
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/cpu.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/timer.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/common.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/error.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/driver.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/usb.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/log.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/heap.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netlink.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/span.hpp)

set(ASTIA_WIFI_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/wifi.km)
set(ASTIA_WIFI_OBJECTS)

foreach(_astia_wifi_source IN LISTS ASTIA_WIFI_SOURCES)
    if(IS_ABSOLUTE ${_astia_wifi_source})
        get_filename_component(_astia_wifi_name ${_astia_wifi_source} NAME_WE)
        set(_astia_wifi_path ${_astia_wifi_source})
    else()
        # Keep same-named files from different subdirectories apart
        # (rtl8188cu/firmware.cpp vs intel8265/firmware.cpp).
        string(REPLACE "/" "_" _astia_wifi_name ${_astia_wifi_source})
        get_filename_component(_astia_wifi_name ${_astia_wifi_name} NAME_WE)
        set(_astia_wifi_path ${CMAKE_CURRENT_SOURCE_DIR}/${_astia_wifi_source})
    endif()
    set(_astia_wifi_object ${CMAKE_CURRENT_BINARY_DIR}/${_astia_wifi_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_astia_wifi_object}
            SOURCE ${_astia_wifi_path}
            COMPILE_OPTIONS
                    -std=c++20 -O2
                    -ffreestanding -fno-builtin -fno-pic -fno-pie
                    -fno-exceptions -fno-rtti -fno-threadsafe-statics
                    -fno-stack-protector -fno-omit-frame-pointer -mno-red-zone
                    -mcmodel=large -fno-asynchronous-unwind-tables
                    -fno-use-cxa-atexit -DASTIA_MODULE_ET_REL=1
                    -Wall -Wextra -Werror -pedantic
                    -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                    -I${CMAKE_CURRENT_SOURCE_DIR}
                    -I${CMAKE_CURRENT_SOURCE_DIR}/../intel8265
            DEPENDS ${ASTIA_WIFI_ABI_HEADERS}
                    ${ASTIA_WIFI_LOCAL_HEADERS}
            COMMENT "Compiling Wi-Fi module ${_astia_wifi_source}")
    list(APPEND ASTIA_WIFI_OBJECTS ${_astia_wifi_object})
endforeach()

if(ASTIA_INTEL8265_DRIVER_OBJECT)
    list(APPEND ASTIA_WIFI_OBJECTS ${ASTIA_INTEL8265_DRIVER_OBJECT})
endif()

add_custom_command(
        OUTPUT ${ASTIA_WIFI_OBJECT}
        COMMAND ${CMAKE_LINKER} -r ${ASTIA_WIFI_OBJECTS}
                -o ${ASTIA_WIFI_OBJECT}
        DEPENDS ${ASTIA_WIFI_OBJECTS}
        COMMENT "Linking Wi-Fi loadable module"
        VERBATIM)

add_custom_target(wifi_module ALL DEPENDS ${ASTIA_WIFI_OBJECT})

set(ASTIA_WIFI_UNIT ${CMAKE_CURRENT_BINARY_DIR}/wifi_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_WIFI_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        COMPILE_OPTIONS -DASTIA_WIFI_HOST_TEST=1
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/wifi_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/netlink_stub.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/core.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/hwsim.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/wpa2.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/aes.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/eapol.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/handshake.cpp
        DEPENDS ${ASTIA_WIFI_LOCAL_HEADERS})

add_custom_target(wifi_unit_target ALL DEPENDS ${ASTIA_WIFI_UNIT})

set(ASTIA_WIFI_WPA2_UNIT ${CMAKE_CURRENT_BINARY_DIR}/wifi_wpa2_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_WIFI_WPA2_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/wpa2_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/wpa2.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/aes.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/eapol.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/handshake.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/wpa2.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/aes.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/eapol.hpp)

add_custom_target(wifi_wpa2_unit_target ALL DEPENDS ${ASTIA_WIFI_WPA2_UNIT})

set(ASTIA_RTL8188CU_CHIP_UNIT ${CMAKE_CURRENT_BINARY_DIR}/rtl8188cu_chip_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8188CU_CHIP_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/chip_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/chip.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/chip.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/registers.hpp)

add_custom_target(rtl8188cu_chip_unit_target ALL DEPENDS ${ASTIA_RTL8188CU_CHIP_UNIT})

set(ASTIA_RTL8188CU_FIRMWARE_UNIT
        ${CMAKE_CURRENT_BINARY_DIR}/rtl8188cu_firmware_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8188CU_FIRMWARE_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/firmware_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/firmware.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/firmware.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/registers.hpp)

add_custom_target(rtl8188cu_firmware_unit_target ALL
        DEPENDS ${ASTIA_RTL8188CU_FIRMWARE_UNIT})

set(ASTIA_RTL8188CU_LOADER_UNIT ${CMAKE_CURRENT_BINARY_DIR}/rtl8188cu_loader_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8188CU_LOADER_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/loader_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/loader.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/firmware.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/loader.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/firmware.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/fake_register_io.hpp)

add_custom_target(rtl8188cu_loader_unit_target ALL
        DEPENDS ${ASTIA_RTL8188CU_LOADER_UNIT})

set(ASTIA_RTL8188CU_MAC_INIT_UNIT
        ${CMAKE_CURRENT_BINARY_DIR}/rtl8188cu_mac_init_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8188CU_MAC_INIT_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/mac_init_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/mac_init.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/chip.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/mac_init.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/chip.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/fake_register_io.hpp)

add_custom_target(rtl8188cu_mac_init_unit_target ALL
        DEPENDS ${ASTIA_RTL8188CU_MAC_INIT_UNIT})

set(ASTIA_RTL8188CU_PHY_INIT_UNIT
        ${CMAKE_CURRENT_BINARY_DIR}/rtl8188cu_phy_init_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8188CU_PHY_INIT_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/phy_init_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/phy_init.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/phy_init.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/phy_tables.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/fake_register_io.hpp)

add_custom_target(rtl8188cu_phy_init_unit_target ALL
        DEPENDS ${ASTIA_RTL8188CU_PHY_INIT_UNIT})

set(ASTIA_RTL8188CU_EFUSE_UNIT ${CMAKE_CURRENT_BINARY_DIR}/rtl8188cu_efuse_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8188CU_EFUSE_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/efuse_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/efuse.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/efuse.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/fake_register_io.hpp)

add_custom_target(rtl8188cu_efuse_unit_target ALL
        DEPENDS ${ASTIA_RTL8188CU_EFUSE_UNIT})

set(ASTIA_RTL8188CU_USB_DATA_UNIT
        ${CMAKE_CURRENT_BINARY_DIR}/rtl8188cu_usb_data_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8188CU_USB_DATA_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/tests/usb_data_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/usb_data.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8188cu/usb_data.hpp)

add_custom_target(rtl8188cu_usb_data_unit_target ALL
        DEPENDS ${ASTIA_RTL8188CU_USB_DATA_UNIT})

if(ASTIA_BUILD_TESTS)
    add_test(NAME wifi_unit COMMAND ${ASTIA_WIFI_UNIT})
    astia_add_test_label(wifi_unit "module;wifi;host;deterministic")
    astia_add_test_label(wifi_unit "sanitizer-host")

    add_test(NAME wifi_wpa2_unit COMMAND ${ASTIA_WIFI_WPA2_UNIT})
    astia_add_test_label(wifi_wpa2_unit "module;wifi;host;deterministic")
    astia_add_test_label(wifi_wpa2_unit "sanitizer-host")

    add_test(NAME rtl8188cu_chip_unit COMMAND ${ASTIA_RTL8188CU_CHIP_UNIT})
    astia_add_test_label(rtl8188cu_chip_unit "module;wifi;host;deterministic")

    add_test(NAME rtl8188cu_firmware_unit
            COMMAND ${ASTIA_RTL8188CU_FIRMWARE_UNIT})
    astia_add_test_label(rtl8188cu_firmware_unit "module;wifi;host;deterministic")

    add_test(NAME rtl8188cu_loader_unit COMMAND ${ASTIA_RTL8188CU_LOADER_UNIT})
    astia_add_test_label(rtl8188cu_loader_unit "module;wifi;host;deterministic")

    add_test(NAME rtl8188cu_mac_init_unit
            COMMAND ${ASTIA_RTL8188CU_MAC_INIT_UNIT})
    astia_add_test_label(rtl8188cu_mac_init_unit "module;wifi;host;deterministic")

    add_test(NAME rtl8188cu_phy_init_unit
            COMMAND ${ASTIA_RTL8188CU_PHY_INIT_UNIT})
    astia_add_test_label(rtl8188cu_phy_init_unit "module;wifi;host;deterministic")

    add_test(NAME rtl8188cu_efuse_unit COMMAND ${ASTIA_RTL8188CU_EFUSE_UNIT})
    astia_add_test_label(rtl8188cu_efuse_unit "module;wifi;host;deterministic")

    add_test(NAME rtl8188cu_usb_data_unit
            COMMAND ${ASTIA_RTL8188CU_USB_DATA_UNIT})
    astia_add_test_label(rtl8188cu_usb_data_unit "module;wifi;host;deterministic")
endif()
