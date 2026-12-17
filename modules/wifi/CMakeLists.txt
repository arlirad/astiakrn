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
        module_main.cpp)

set(ASTIA_WIFI_LOCAL_HEADERS
        ${CMAKE_CURRENT_SOURCE_DIR}/wifi.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/hwsim.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/netlink.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../intel8265/driver.hpp)

set(ASTIA_WIFI_ABI_HEADERS
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/api/errno.h
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/api/wifi.h
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/common.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/log.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netlink.hpp)

set(ASTIA_WIFI_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/wifi.km)
set(ASTIA_WIFI_OBJECTS)

foreach(_astia_wifi_source IN LISTS ASTIA_WIFI_SOURCES)
    get_filename_component(_astia_wifi_name ${_astia_wifi_source} NAME_WE)
    set(_astia_wifi_object ${CMAKE_CURRENT_BINARY_DIR}/${_astia_wifi_name}.module.o)
    if(IS_ABSOLUTE ${_astia_wifi_source})
        set(_astia_wifi_path ${_astia_wifi_source})
    else()
        set(_astia_wifi_path ${CMAKE_CURRENT_SOURCE_DIR}/${_astia_wifi_source})
    endif()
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
        COMMAND ${CMAKE_CXX_COMPILER} -nostdlib -r ${ASTIA_WIFI_OBJECTS}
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

if(ASTIA_BUILD_TESTS)
    add_test(NAME wifi_unit COMMAND ${ASTIA_WIFI_UNIT})
    astia_add_test_label(wifi_unit "module;wifi;host;deterministic")
    astia_add_test_label(wifi_unit "sanitizer-host")

    add_test(NAME wifi_wpa2_unit COMMAND ${ASTIA_WIFI_WPA2_UNIT})
    astia_add_test_label(wifi_wpa2_unit "module;wifi;host;deterministic")
    astia_add_test_label(wifi_wpa2_unit "sanitizer-host")
endif()
