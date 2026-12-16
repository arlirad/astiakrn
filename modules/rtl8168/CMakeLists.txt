set(ASTIA_RTL8168_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/rtl8168.km)
set(ASTIA_RTL8168_UNIT ${CMAKE_CURRENT_BINARY_DIR}/rtl8168_unit)

set(ASTIA_RTL8168_ABI_HEADERS
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/interrupts.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/endian.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/dev/irq.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/dev/pci_irq.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/regs.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/bus.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netdev.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/registry.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/tx_path.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/tx_request.hpp)

set(ASTIA_RTL8168_SOURCES
        rtl8168.cpp
        drivers/rtl8168_driver.cpp)

set(ASTIA_RTL8168_LOCAL_HEADERS
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8168.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/rtl8168_protocol.hpp)

set(ASTIA_RTL8168_OBJECTS)

foreach(_astia_rtl8168_source IN LISTS ASTIA_RTL8168_SOURCES)
    get_filename_component(_astia_rtl8168_name ${_astia_rtl8168_source} NAME_WE)
    set(_astia_rtl8168_object ${CMAKE_CURRENT_BINARY_DIR}/${_astia_rtl8168_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_astia_rtl8168_object}
            SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/${_astia_rtl8168_source}
            COMPILE_OPTIONS
                    -std=c++20 -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie
                    -fno-exceptions -fno-rtti -fno-threadsafe-statics
                    -fno-stack-protector -fno-omit-frame-pointer -mno-red-zone
                    -mcmodel=large -fno-asynchronous-unwind-tables -fno-use-cxa-atexit
                    -DASTIA_MODULE_ET_REL=1
                    -Wall -Wextra -Werror -pedantic
                    -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                    -I${CMAKE_CURRENT_SOURCE_DIR}
            DEPENDS ${ASTIA_RTL8168_LOCAL_HEADERS}
                    ${ASTIA_RTL8168_ABI_HEADERS}
            COMMENT "Compiling RTL8168 module ${_astia_rtl8168_source}")
    list(APPEND ASTIA_RTL8168_OBJECTS ${_astia_rtl8168_object})
endforeach()

add_custom_command(
        OUTPUT ${ASTIA_RTL8168_OBJECT}
        COMMAND ${CMAKE_LINKER} -r ${ASTIA_RTL8168_OBJECTS} -o ${ASTIA_RTL8168_OBJECT}
        DEPENDS ${ASTIA_RTL8168_OBJECTS}
        COMMENT "Linking RTL8168 loadable module"
        VERBATIM)

add_custom_target(rtl8168_module ALL DEPENDS ${ASTIA_RTL8168_OBJECT})

astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8168_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/rtl8168_protocol_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8168_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/regs.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net.hpp)

add_custom_target(rtl8168_unit_target ALL DEPENDS ${ASTIA_RTL8168_UNIT})

set(ASTIA_RTL8168_START_UNIT ${CMAKE_CURRENT_BINARY_DIR}/rtl8168_start_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_RTL8168_START_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/rtl8168_start_test.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rtl8168.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8168.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rtl8168_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netdev.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp)
add_custom_target(rtl8168_start_target ALL DEPENDS ${ASTIA_RTL8168_START_UNIT})

if(ASTIA_BUILD_TESTS)
    add_test(NAME rtl8168_protocol_unit COMMAND ${ASTIA_RTL8168_UNIT})
    astia_add_test_label(rtl8168_protocol_unit "module;rtl8168;host;deterministic")
    astia_add_test_label(rtl8168_protocol_unit "sanitizer-host")
    add_test(NAME rtl8168_start_unit COMMAND ${ASTIA_RTL8168_START_UNIT})
    astia_add_test_label(rtl8168_start_unit "module;rtl8168;host;deterministic;start")
    astia_add_test_label(rtl8168_start_unit "sanitizer-host")
endif()
