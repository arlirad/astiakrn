set(ASTIA_AHCI_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/ahci.km)
set(ASTIA_AHCI_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ahci_unit)

set(ASTIA_AHCI_SOURCES
        ahci.cpp
        drivers/ahci_driver.cpp)
set(ASTIA_AHCI_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/ahci.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/ahci_protocol.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/spinlock_guard.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/dev/blk/blkdev.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/dev/device_file.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/share.hpp)

set(ASTIA_AHCI_OBJECTS)
foreach(_source IN LISTS ASTIA_AHCI_SOURCES)
    get_filename_component(_name ${_source} NAME_WE)
    set(_object ${CMAKE_CURRENT_BINARY_DIR}/${_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_object}
            SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/${_source}
            COMPILE_OPTIONS
                    -std=c++20 -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie
                    -fno-exceptions -fno-rtti -fno-threadsafe-statics
                    -fno-stack-protector -fno-omit-frame-pointer -mno-red-zone
                    -mcmodel=large -fno-asynchronous-unwind-tables -fno-use-cxa-atexit
                    -DASTIA_MODULE_ET_REL=1 -Wall -Wextra -Werror -pedantic
                    -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                    -I${CMAKE_CURRENT_SOURCE_DIR}
            DEPENDS ${ASTIA_AHCI_DEPENDS}
            COMMENT "Compiling AHCI module ${_source}")
    list(APPEND ASTIA_AHCI_OBJECTS ${_object})
endforeach()

add_custom_command(
        OUTPUT ${ASTIA_AHCI_OBJECT}
        COMMAND ${CMAKE_LINKER} -r ${ASTIA_AHCI_OBJECTS} -o ${ASTIA_AHCI_OBJECT}
        DEPENDS ${ASTIA_AHCI_OBJECTS}
        COMMENT "Linking AHCI loadable module"
        VERBATIM)
add_custom_target(ahci_module ALL DEPENDS ${ASTIA_AHCI_OBJECT})

astia_add_host_unit(
        OUTPUT ${ASTIA_AHCI_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/ahci_protocol_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/ahci_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp)
add_custom_target(ahci_unit_target ALL DEPENDS ${ASTIA_AHCI_UNIT})

set(ASTIA_AHCI_SUBMIT_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ahci_submit_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_AHCI_SUBMIT_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/ahci_submit_test.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/ahci_submit_support.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ahci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ahci.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ahci_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/completion.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/dev/blk/blkdev.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp)
add_custom_target(ahci_submit_target ALL DEPENDS ${ASTIA_AHCI_SUBMIT_UNIT})

add_custom_target(ahci_qemu_probe_smoke
        COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu.sh
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        VERBATIM)

if(ASTIA_BUILD_TESTS)
    add_test(NAME ahci_protocol_unit COMMAND ${ASTIA_AHCI_UNIT})
    astia_add_test_label(ahci_protocol_unit "module;ahci;host;deterministic")
    astia_add_test_label(ahci_protocol_unit "sanitizer-host")

    add_test(NAME ahci_submit_unit COMMAND ${ASTIA_AHCI_SUBMIT_UNIT})
    astia_add_test_label(ahci_submit_unit "module;ahci;host;deterministic")
    astia_add_test_label(ahci_submit_unit "sanitizer-host")

    if(ASTIA_MODULE_QEMU)
        add_test(NAME ahci_qemu_module_load
                 COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu.sh)
        set_tests_properties(ahci_qemu_module_load
                             PROPERTIES LABELS "module;ahci;qemu;deterministic"
                             ENVIRONMENT
                             "ASTIA_TEST_BUILD=${CMAKE_BINARY_DIR};ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/ahci-artifacts"
                             FIXTURES_REQUIRED astia-qemu-artifacts
                             RESOURCE_LOCK astia-qemu)
    endif()
endif()
