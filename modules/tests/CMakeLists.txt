add_library(astia_module_fixtures INTERFACE)
include(${ASTIA_KERNEL_SOURCE_DIR}/cmake/AstiaCTest.cmake)

target_include_directories(astia_module_fixtures INTERFACE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_ARCH_INCLUDE_DIR})

set(ASTIA_TYPED_HEADERS
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/io.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/dev/blk/blkdev.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/dev/chr/chrdev.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/driver.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/proc/thread.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/proc/user_mem.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/strings.hpp)
set(ASTIA_TYPED_HEADER_OBJECTS)
foreach(ASTIA_TYPED_HEADER IN LISTS ASTIA_TYPED_HEADERS)
    get_filename_component(ASTIA_TYPED_HEADER_NAME ${ASTIA_TYPED_HEADER} NAME)
    string(REPLACE "." "_" ASTIA_TYPED_HEADER_NAME ${ASTIA_TYPED_HEADER_NAME})
    set(ASTIA_TYPED_HEADER_OBJECT
            ${CMAKE_CURRENT_BINARY_DIR}/${ASTIA_TYPED_HEADER_NAME}_typed_standalone_cxx.o)
    astia_add_module_object(
            OUTPUT ${ASTIA_TYPED_HEADER_OBJECT}
            SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/typed_header_alone.cpp
            COMPILE_OPTIONS
                    -std=c++20 -Wall -Wextra -Werror -pedantic
                    -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                    -include ${ASTIA_TYPED_HEADER}
            DEPENDS ${ASTIA_TYPED_HEADER})
    list(APPEND ASTIA_TYPED_HEADER_OBJECTS ${ASTIA_TYPED_HEADER_OBJECT})
endforeach()
add_custom_target(astia_typed_header_alone ALL DEPENDS ${ASTIA_TYPED_HEADER_OBJECTS})

set(ASTIA_TYPED_MODULE_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/typed_block_module.km)
astia_add_module_object(
        OUTPUT ${ASTIA_TYPED_MODULE_OBJECT}
        SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/typed_block_module.cpp
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffreestanding -fno-pic -fno-pie -fno-exceptions -fno-rtti
                -fno-threadsafe-statics -fno-stack-protector -fno-omit-frame-pointer
                -mcmodel=large -fno-asynchronous-unwind-tables
                -DASTIA_MODULE_ET_REL=1
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
        DEPENDS ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/resume_queue.hpp
                ${ASTIA_TYPED_HEADERS})
add_custom_target(astia_typed_module ALL DEPENDS ${ASTIA_TYPED_MODULE_OBJECT})

# A module may include the port-owned context classes.  That view is the
# generic include root plus the build-selected port overlay, exactly what the
# module SDK ships for the target.
set(ASTIA_ARCH_CONTEXT_MODULE_OBJECT
        ${CMAKE_CURRENT_BINARY_DIR}/arch_context_module.km)
astia_add_module_object(
        OUTPUT ${ASTIA_ARCH_CONTEXT_MODULE_OBJECT}
        SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/arch_context_module.cpp
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -ffreestanding -fno-pic -fno-pie -fno-exceptions -fno-rtti
                -fno-threadsafe-statics -fno-stack-protector -fno-omit-frame-pointer
                -mcmodel=large -fno-asynchronous-unwind-tables
                -DASTIA_MODULE_ET_REL=1
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
        DEPENDS ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/context.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/interrupts.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/signal.hpp
                ${ASTIA_ARCH_INCLUDE_DIR}/astia/arch/syscall_image.hpp
                ${ASTIA_ARCH_INCLUDE_DIR}/astia/arch/interrupt_frame.hpp)
add_custom_target(astia_arch_context_module ALL
        DEPENDS ${ASTIA_ARCH_CONTEXT_MODULE_OBJECT})
if(ASTIA_BUILD_TESTS)
    add_test(NAME module_load_line_harness
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/assert_module_load_test.sh
                     ${CMAKE_CURRENT_SOURCE_DIR}/../assert-module-load.sh)
    astia_add_test_label(module_load_line_harness
            "module;host;deterministic;harness")

    add_test(NAME astia_arch_context_module_build
             COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
                     --target astia_arch_context_module)
    set_tests_properties(astia_arch_context_module_build
            PROPERTIES RESOURCE_LOCK astia-build-tree)
    astia_add_test_label(astia_arch_context_module_build
            "module;abi;deterministic")
endif()

set(ASTIA_TYPED_LAYOUT ${CMAKE_CURRENT_BINARY_DIR}/typed_contract_layout)
astia_add_host_unit(
        OUTPUT ${ASTIA_TYPED_LAYOUT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/typed_contract_layout.cpp
        DEPENDS ${ASTIA_TYPED_HEADERS})
add_custom_target(astia_typed_contract_layout_target ALL DEPENDS ${ASTIA_TYPED_LAYOUT})
if(ASTIA_BUILD_TESTS)
    add_test(NAME astia_typed_contract_layout COMMAND ${ASTIA_TYPED_LAYOUT})
    astia_add_test_label(astia_typed_contract_layout "sanitizer-host")
endif()

set(ASTIA_PCI_BAR_CONFORMANCE
        ${CMAKE_CURRENT_BINARY_DIR}/pci_bar_ownership_conformance)
astia_add_host_unit(
        OUTPUT ${ASTIA_PCI_BAR_CONFORMANCE}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/pci_bar_ownership_conformance_test.cpp
        DEPENDS ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp)
add_custom_target(pci_bar_ownership_conformance_target ALL
        DEPENDS ${ASTIA_PCI_BAR_CONFORMANCE})
if(ASTIA_BUILD_TESTS)
    add_test(NAME pci_bar_ownership_conformance COMMAND ${ASTIA_PCI_BAR_CONFORMANCE})
    astia_add_test_label(pci_bar_ownership_conformance
            "module;host;deterministic;pci")
    astia_add_test_label(pci_bar_ownership_conformance "sanitizer-host")
endif()

astia_append_test_label("module;abi;deterministic")
