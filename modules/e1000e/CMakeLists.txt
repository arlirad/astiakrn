set(ASTIA_E1000E_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/e1000e.km)
set(ASTIA_E1000E_UNIT ${CMAKE_CURRENT_BINARY_DIR}/e1000e_unit)

set(ASTIA_E1000E_ABI_HEADERS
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

set(ASTIA_E1000E_SOURCES
        e1000e.cpp
        drivers/e1000e_driver.cpp)

set(ASTIA_E1000E_LOCAL_HEADERS
        ${CMAKE_CURRENT_SOURCE_DIR}/e1000e.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/e1000e_protocol.hpp)

set(ASTIA_E1000E_OBJECTS)

foreach(_astia_e1000e_source IN LISTS ASTIA_E1000E_SOURCES)
    get_filename_component(_astia_e1000e_name ${_astia_e1000e_source} NAME_WE)
    set(_astia_e1000e_object ${CMAKE_CURRENT_BINARY_DIR}/${_astia_e1000e_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_astia_e1000e_object}
            SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/${_astia_e1000e_source}
            COMPILE_OPTIONS
                    -std=c++20 -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie
                    -fno-exceptions -fno-rtti -fno-threadsafe-statics
                    -fno-stack-protector -fno-omit-frame-pointer -mno-red-zone
                    -mcmodel=large -fno-asynchronous-unwind-tables -fno-use-cxa-atexit
                    -DASTIA_MODULE_ET_REL=1
                    -Wall -Wextra -Werror -pedantic
                    -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                    -I${CMAKE_CURRENT_SOURCE_DIR}
            DEPENDS ${ASTIA_E1000E_LOCAL_HEADERS}
                    ${ASTIA_E1000E_ABI_HEADERS}
            COMMENT "Compiling e1000e module ${_astia_e1000e_source}")
    list(APPEND ASTIA_E1000E_OBJECTS ${_astia_e1000e_object})
endforeach()

add_custom_command(
        OUTPUT ${ASTIA_E1000E_OBJECT}
        COMMAND ${CMAKE_LINKER} -r ${ASTIA_E1000E_OBJECTS} -o ${ASTIA_E1000E_OBJECT}
        DEPENDS ${ASTIA_E1000E_OBJECTS}
        COMMENT "Linking e1000e loadable module"
        VERBATIM)

add_custom_target(e1000e_module ALL DEPENDS ${ASTIA_E1000E_OBJECT})

astia_add_host_unit(
        OUTPUT ${ASTIA_E1000E_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/e1000e_protocol_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/e1000e_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/regs.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net.hpp)

add_custom_target(e1000e_unit_target ALL DEPENDS ${ASTIA_E1000E_UNIT})

set(ASTIA_E1000E_START_UNIT ${CMAKE_CURRENT_BINARY_DIR}/e1000e_start_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_E1000E_START_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/e1000e_start_test.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/e1000e.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/e1000e.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/e1000e_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netdev.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp)
add_custom_target(e1000e_start_target ALL DEPENDS ${ASTIA_E1000E_START_UNIT})

if(ASTIA_BUILD_TESTS)
    add_test(NAME e1000e_protocol_unit COMMAND ${ASTIA_E1000E_UNIT})
    astia_add_test_label(e1000e_protocol_unit "module;e1000e;host;deterministic")
    astia_add_test_label(e1000e_protocol_unit "sanitizer-host")
    add_test(NAME e1000e_start_unit COMMAND ${ASTIA_E1000E_START_UNIT})
    astia_add_test_label(e1000e_start_unit "module;e1000e;host;deterministic;start")
    astia_add_test_label(e1000e_start_unit "sanitizer-host")
endif()

if(ASTIA_BUILD_TESTS AND ASTIA_MODULE_QEMU)
    add_test(NAME e1000e_qemu_module_load
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu-load.sh)
    set_tests_properties(e1000e_qemu_module_load
                         PROPERTIES LABELS "module;e1000e;qemu;deterministic"
                         ENVIRONMENT "ASTIA_TEST_BUILD=${CMAKE_BINARY_DIR};ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/e1000e-artifacts"
                         FIXTURES_REQUIRED astia-qemu-artifacts
                         RESOURCE_LOCK astia-qemu)
endif()
