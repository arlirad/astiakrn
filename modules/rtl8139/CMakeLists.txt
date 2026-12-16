set(ASTIA_RTL8139_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/rtl8139.km)
set(ASTIA_RTL8139_UNIT ${CMAKE_CURRENT_BINARY_DIR}/rtl8139_unit)

set(ASTIA_RTL8139_ABI_HEADERS
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/acpi.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/interrupts.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/timer.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/timer.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/bus.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netdev.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/packet_view.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/registry.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/tx_path.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/tx_request.hpp)

set(ASTIA_RTL8139_SOURCES
        rtl8139.cpp
        rtl8139_selftest.cpp
        drivers/rtl8139_driver.cpp)

set(ASTIA_RTL8139_LOCAL_HEADERS
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_protocol.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_selftest.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_teardown.hpp)

set(ASTIA_RTL8139_OBJECTS)

foreach(_astia_rtl8139_source IN LISTS ASTIA_RTL8139_SOURCES)
    get_filename_component(_astia_rtl8139_name ${_astia_rtl8139_source} NAME_WE)
    set(_astia_rtl8139_object ${CMAKE_CURRENT_BINARY_DIR}/${_astia_rtl8139_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_astia_rtl8139_object}
            SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/${_astia_rtl8139_source}
            COMPILE_OPTIONS
                    -std=c++20 -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie
                    -fno-exceptions -fno-rtti -fno-threadsafe-statics
                    -fno-stack-protector -fno-omit-frame-pointer -mno-red-zone
                    -mcmodel=large -fno-asynchronous-unwind-tables -fno-use-cxa-atexit
                    -DASTIA_MODULE_ET_REL=1
                    -Wall -Wextra -Werror -pedantic
                    -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                    -I${CMAKE_CURRENT_SOURCE_DIR}
            DEPENDS ${ASTIA_RTL8139_LOCAL_HEADERS}
                    ${ASTIA_RTL8139_ABI_HEADERS}
            COMMENT "Compiling RTL8139 module ${_astia_rtl8139_source}")
    list(APPEND ASTIA_RTL8139_OBJECTS ${_astia_rtl8139_object})
endforeach()

add_custom_command(
        OUTPUT ${ASTIA_RTL8139_OBJECT}
        COMMAND ${CMAKE_LINKER} -r ${ASTIA_RTL8139_OBJECTS} -o ${ASTIA_RTL8139_OBJECT}
        DEPENDS ${ASTIA_RTL8139_OBJECTS}
        COMMENT "Linking RTL8139 loadable module"
        VERBATIM)

add_custom_target(rtl8139_module ALL DEPENDS ${ASTIA_RTL8139_OBJECT})

astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8139_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/rtl8139_protocol_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_protocol.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_teardown.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/bus.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netdev.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/packet_view.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/registry.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/tx_path.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/tx_request.hpp)

add_custom_target(rtl8139_unit_target ALL DEPENDS ${ASTIA_RTL8139_UNIT})

set(ASTIA_RTL8139_TEARDOWN_UNIT ${CMAKE_CURRENT_BINARY_DIR}/rtl8139_teardown_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8139_TEARDOWN_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic -pthread
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/rtl8139_teardown_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_selftest.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/core/timer.cpp
        LINK_OPTIONS -Wl,--gc-sections -pthread
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_protocol.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_teardown.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/timer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netdev.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/core/timer.cpp)
add_custom_target(rtl8139_teardown_target ALL DEPENDS ${ASTIA_RTL8139_TEARDOWN_UNIT})

set(ASTIA_RTL8139_START_UNIT ${CMAKE_CURRENT_BINARY_DIR}/rtl8139_start_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8139_START_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/rtl8139_start_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_selftest.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_protocol.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8139_teardown.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netdev.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp)
add_custom_target(rtl8139_start_target ALL DEPENDS ${ASTIA_RTL8139_START_UNIT})

if(ASTIA_BUILD_TESTS)
    add_test(NAME rtl8139_protocol_unit COMMAND ${ASTIA_RTL8139_UNIT})
    astia_add_test_label(rtl8139_protocol_unit "sanitizer-host")
    add_test(NAME rtl8139_teardown_unit COMMAND ${ASTIA_RTL8139_TEARDOWN_UNIT})
    set_tests_properties(rtl8139_teardown_unit PROPERTIES TIMEOUT 30)
    astia_add_test_label(rtl8139_teardown_unit
                         "module;rtl8139;host;deterministic;teardown")
    astia_add_test_label(rtl8139_teardown_unit "sanitizer-host")
    add_test(NAME rtl8139_start_unit COMMAND ${ASTIA_RTL8139_START_UNIT})
    astia_add_test_label(rtl8139_start_unit
                         "module;rtl8139;host;deterministic;start")
    astia_add_test_label(rtl8139_start_unit "sanitizer-host")
endif()

add_custom_target(rtl8139_qemu_probe_smoke
        COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu.sh
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        VERBATIM)

if(ASTIA_BUILD_TESTS AND ASTIA_MODULE_QEMU)
    add_test(NAME rtl8139_qemu_module_load
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu-load.sh)
    set_tests_properties(rtl8139_qemu_module_load
                         PROPERTIES LABELS "module;rtl8139;qemu;deterministic"
                         ENVIRONMENT "ASTIA_TEST_BUILD=${CMAKE_BINARY_DIR};ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/rtl8139-artifacts"
                         FIXTURES_REQUIRED astia-qemu-artifacts
                         RESOURCE_LOCK astia-qemu)
endif()
