set(ASTIA_NVME_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/nvme.km)
set(ASTIA_NVME_MSIX_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/nvme-msix.km)
set(ASTIA_NVME_POLLING_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/nvme-polling.km)
include(${ASTIA_KERNEL_SOURCE_DIR}/cmake/AstiaCTest.cmake)

option(ASTIA_NVME_FORCE_POLLING "Build the NVMe fixture without MSI-X" OFF)
if (ASTIA_NVME_FORCE_POLLING)
    set(ASTIA_NVME_MODE -DASTIA_NVME_FORCE_POLLING=1)
else ()
    set(ASTIA_NVME_MODE)
endif ()

set(ASTIA_NVME_COMMON_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/nvme.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/nvme_protocol.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/cpu.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/resume_queue.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/proc/user_mem.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/shptr.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/dev/blk/blkdev.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp)

function(astia_nvme_add_variant target output)
        astia_add_module_object(
                OUTPUT ${output}
                SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/nvme.cpp
                COMPILE_OPTIONS
                        -std=c++20 -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-exceptions -fno-rtti -fno-use-cxa-atexit -fno-unwind-tables
                        -fno-exceptions -fno-rtti -fno-threadsafe-statics
                        -fno-stack-protector -fno-omit-frame-pointer -mno-red-zone
                        -mcmodel=large -fno-asynchronous-unwind-tables -fno-use-cxa-atexit
                        -DASTIA_MODULE_ET_REL=1
                        -Wall -Wextra -Werror -pedantic
                        ${ARGN}
                        -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                        
                DEPENDS ${ASTIA_NVME_COMMON_DEPENDS}
                COMMENT "Compiling NVMe ${target} loadable module")
        add_custom_target(${target} ALL DEPENDS ${output})
endfunction()

astia_nvme_add_variant(nvme_module ${ASTIA_NVME_OBJECT} ${ASTIA_NVME_MODE})
astia_nvme_add_variant(nvme_msix_module ${ASTIA_NVME_MSIX_OBJECT})
astia_nvme_add_variant(nvme_polling_module ${ASTIA_NVME_POLLING_OBJECT}
        -DASTIA_NVME_FORCE_POLLING=1)

add_custom_target(nvme_host_tests
        COMMAND ${CMAKE_COMMAND} -E env
                NVME_HOST_TEST_BUILD=${CMAKE_CURRENT_BINARY_DIR}/nvme-host-artifacts
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/run-host.sh
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        VERBATIM)

set(ASTIA_NVME_TEARDOWN_UNIT ${CMAKE_CURRENT_BINARY_DIR}/nvme_teardown_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_NVME_TEARDOWN_UNIT}
        COMPILE_OPTIONS
                -DASTIA_HOST_TEST=1
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${CMAKE_CURRENT_SOURCE_DIR}/../..
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/nvme_teardown_test.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/nvme_test_support.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/nvme.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/nvme_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/proc/user_mem.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp)
add_custom_target(nvme_teardown_target ALL DEPENDS ${ASTIA_NVME_TEARDOWN_UNIT})

set(ASTIA_NVME_START_UNIT ${CMAKE_CURRENT_BINARY_DIR}/nvme_start_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_NVME_START_UNIT}
        COMPILE_OPTIONS
                -DASTIA_HOST_TEST=1
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${CMAKE_CURRENT_SOURCE_DIR}/../..
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/nvme_start_test.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/nvme_test_support.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/nvme.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/nvme_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/proc/user_mem.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp)
add_custom_target(nvme_start_target ALL DEPENDS ${ASTIA_NVME_START_UNIT})

set(ASTIA_NVME_ASYNC_UNIT ${CMAKE_CURRENT_BINARY_DIR}/nvme_async_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_NVME_ASYNC_UNIT}
        COMPILE_OPTIONS
                -DASTIA_HOST_TEST=1
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${CMAKE_CURRENT_SOURCE_DIR}/../..
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/nvme_async_test.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/nvme_test_support.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/nvme.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/nvme_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/proc/user_mem.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp)
add_custom_target(nvme_async_target ALL DEPENDS ${ASTIA_NVME_ASYNC_UNIT})
if(ASTIA_BUILD_TESTS)
    add_test(NAME nvme_protocol_unit
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/run-host.sh)
    set_tests_properties(nvme_protocol_unit PROPERTIES
            ENVIRONMENT "NVME_HOST_TEST_BUILD=${CMAKE_CURRENT_BINARY_DIR}/nvme-host-artifacts")
    astia_add_test_label(nvme_protocol_unit "module;nvme;host;deterministic")
    astia_add_test_label(nvme_protocol_unit "sanitizer-host")
    set_tests_properties(nvme_protocol_unit PROPERTIES
            ENVIRONMENT
            "ASTIA_HOST_SANITIZER_FLAGS=${ASTIA_HOST_SANITIZER_COMPILE_OPTIONS};ASTIA_HOST_CXX_COMPILER=${CMAKE_CXX_COMPILER};ASTIA_ARCH=${ARCH}")
    add_test(NAME nvme_teardown_unit COMMAND ${ASTIA_NVME_TEARDOWN_UNIT})
    astia_add_test_label(nvme_teardown_unit
            "module;nvme;host;deterministic;teardown")
    astia_add_test_label(nvme_teardown_unit "sanitizer-host")
    add_test(NAME nvme_start_unit COMMAND ${ASTIA_NVME_START_UNIT})
    astia_add_test_label(nvme_start_unit "module;nvme;host;deterministic;start")
    astia_add_test_label(nvme_start_unit "sanitizer-host")
    add_test(NAME nvme_async_unit COMMAND ${ASTIA_NVME_ASYNC_UNIT})
    astia_add_test_label(nvme_async_unit "module;nvme;host;deterministic;async")
    astia_add_test_label(nvme_async_unit "sanitizer-host")
endif()
