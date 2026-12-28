set(ASTIA_VIRTIO_BLK_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/virtio_blk.km)
include(${ASTIA_KERNEL_SOURCE_DIR}/cmake/AstiaCTest.cmake)

set(ASTIA_VIRTIO_BLK_UNIT ${CMAKE_CURRENT_BINARY_DIR}/virtio_blk_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_VIRTIO_BLK_UNIT}
        COMPILE_OPTIONS
                -DASTIA_HOST_TEST=1
                -std=c++20 -Wall -Wextra -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/virtio_blk_unit.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/virtio_blk_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/shptr.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/dev/blk/blkdev.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp)
add_custom_target(virtio_blk_unit_target ALL DEPENDS ${ASTIA_VIRTIO_BLK_UNIT})
if(ASTIA_BUILD_TESTS)
    add_test(NAME virtio_blk_unit COMMAND ${ASTIA_VIRTIO_BLK_UNIT})
    astia_append_test_label("module;virtio;host;deterministic")
    astia_add_test_label(virtio_blk_unit "sanitizer-host")
endif()

set(ASTIA_VIRTIO_BLK_TEARDOWN_UNIT ${CMAKE_CURRENT_BINARY_DIR}/virtio_blk_teardown_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_VIRTIO_BLK_TEARDOWN_UNIT}
        COMPILE_OPTIONS
                -DASTIA_HOST_TEST=1
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${CMAKE_CURRENT_SOURCE_DIR}/../..
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/virtio_teardown_test.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/virtio_blk.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/virtio_blk_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp)
add_custom_target(virtio_blk_teardown_target ALL DEPENDS ${ASTIA_VIRTIO_BLK_TEARDOWN_UNIT})
if(ASTIA_BUILD_TESTS)
    add_test(NAME virtio_blk_teardown_unit
             COMMAND ${ASTIA_VIRTIO_BLK_TEARDOWN_UNIT})
    astia_append_test_label("module;virtio;host;deterministic;teardown")
    astia_add_test_label(virtio_blk_teardown_unit "sanitizer-host")
endif()

set(ASTIA_VIRTIO_BLK_START_UNIT ${CMAKE_CURRENT_BINARY_DIR}/virtio_blk_start_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_VIRTIO_BLK_START_UNIT}
        COMPILE_OPTIONS
                -DASTIA_HOST_TEST=1
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${CMAKE_CURRENT_SOURCE_DIR}/../..
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/virtio_start_test.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/virtio_test_support.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/virtio_blk.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/virtio_blk_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp)
add_custom_target(virtio_blk_start_target ALL DEPENDS ${ASTIA_VIRTIO_BLK_START_UNIT})
if(ASTIA_BUILD_TESTS)
    add_test(NAME virtio_blk_start_unit
             COMMAND ${ASTIA_VIRTIO_BLK_START_UNIT})
    astia_append_test_label("module;virtio;host;deterministic;start")
    astia_add_test_label(virtio_blk_start_unit "sanitizer-host")
endif()

set(ASTIA_VIRTIO_BLK_ASYNC_ERROR_UNIT ${CMAKE_CURRENT_BINARY_DIR}/virtio_blk_async_error_unit)
astia_add_host_unit(
        OUTPUT ${ASTIA_VIRTIO_BLK_ASYNC_ERROR_UNIT}
        COMPILE_OPTIONS
                -DASTIA_HOST_TEST=1
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffunction-sections -fdata-sections
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${CMAKE_CURRENT_SOURCE_DIR}/../..
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/virtio_async_error_test.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/virtio_blk.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/virtio_blk_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp)
add_custom_target(virtio_blk_async_error_target ALL DEPENDS ${ASTIA_VIRTIO_BLK_ASYNC_ERROR_UNIT})
if(ASTIA_BUILD_TESTS)
    add_test(NAME virtio_blk_async_error
             COMMAND ${ASTIA_VIRTIO_BLK_ASYNC_ERROR_UNIT})
    astia_append_test_label("module;virtio;host;deterministic;async-error")
    astia_add_test_label(virtio_blk_async_error "sanitizer-host")
endif()

astia_add_module_object(
        OUTPUT ${ASTIA_VIRTIO_BLK_OBJECT}
        SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/virtio_blk.cpp
        COMPILE_OPTIONS
                -O2 -std=c++20 -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-exceptions -fno-rtti -fno-use-cxa-atexit -fno-unwind-tables
                -fno-exceptions -fno-rtti -fno-threadsafe-statics
                -fno-stack-protector -fno-omit-frame-pointer -mno-red-zone
                -mcmodel=large -fno-asynchronous-unwind-tables -fno-use-cxa-atexit
                -DASTIA_MODULE_ET_REL=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/virtio_blk_protocol.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/resume_queue.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/shptr.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/dev/blk/blkdev.hpp
        COMMENT "Compiling virtio-blk loadable module")

add_custom_target(virtio_blk_module ALL DEPENDS ${ASTIA_VIRTIO_BLK_OBJECT})
