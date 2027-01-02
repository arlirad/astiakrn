set(ASTIA_USB_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/usb.km)
include(${ASTIA_KERNEL_SOURCE_DIR}/cmake/AstiaCTest.cmake)
set(ASTIA_USB_UNIT ${CMAKE_CURRENT_BINARY_DIR}/usb_unit)
set(ASTIA_USB_ENUMERATION_UNIT ${CMAKE_CURRENT_BINARY_DIR}/usb_enumeration_unit)
set(ASTIA_USB_DMA_UNIT ${CMAKE_CURRENT_BINARY_DIR}/usb_dma_unit)
set(ASTIA_USB_MMIO_WIDTH_UNIT ${CMAKE_CURRENT_BINARY_DIR}/usb_mmio_width_unit)

set(ASTIA_USB_ABI_HEADERS
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/input/device.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/input/event.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/input/key.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mapping.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/proc/thread.hpp)

set(ASTIA_USB_SOURCES xhci.cpp ehci.cpp ohci.cpp uhci.cpp musb.cpp)
set(ASTIA_USB_OBJECTS)

# The EHCI/OHCI probes target the A10's controller window, which only the
# sun4i port maps; the other ARMv7 platforms must not touch 0x01c14000.
set(ASTIA_USB_PLATFORM_FLAGS)
set(ASTIA_USB_PLATFORM_INCLUDES)
if(ARCH STREQUAL "armv7" AND PLATFORM STREQUAL "sun4i")
    list(APPEND ASTIA_USB_PLATFORM_FLAGS -DASTIA_USB_EHCI_SUN4I=1
            -DASTIA_USB_OHCI_SUN4I=1 -DASTIA_USB_MUSB_SUN4I=1)
    list(APPEND ASTIA_USB_PLATFORM_INCLUDES
            -I${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4i)
endif()

foreach(_astia_usb_source IN LISTS ASTIA_USB_SOURCES)
    get_filename_component(_astia_usb_name ${_astia_usb_source} NAME_WE)
    set(_astia_usb_part ${CMAKE_CURRENT_BINARY_DIR}/${_astia_usb_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_astia_usb_part}
            SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/${_astia_usb_source}
            COMPILE_OPTIONS
                    -std=c++20 -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie
                    -fno-exceptions -fno-rtti -fno-threadsafe-statics
                    -fno-stack-protector -fno-omit-frame-pointer ${ASTIA_MODULE_ARCH_FLAGS}
                    -fno-asynchronous-unwind-tables -fno-use-cxa-atexit
                    -DASTIA_MODULE_ET_REL=1 ${ASTIA_USB_PLATFORM_FLAGS}
                    ${ASTIA_USB_PLATFORM_INCLUDES}
                    -Wall -Wextra -Werror -pedantic
                    -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                    
                    -I${CMAKE_CURRENT_SOURCE_DIR}
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/usb_protocol.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/rndis.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/ncm.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/ecm.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/xhci.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/ehci.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/musb.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/ohci.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/uhci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/usb_toggle.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/mmio_width.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/mapping.hpp
                    ${CMAKE_CURRENT_SOURCE_DIR}/usb_bus.hpp
                    ${ASTIA_USB_ABI_HEADERS}
            COMMENT "Compiling USB module ${_astia_usb_source}")

    list(APPEND ASTIA_USB_OBJECTS ${_astia_usb_part})

    if(_astia_usb_name STREQUAL "xhci")
        set(ASTIA_USB_XHCI_OBJECT ${_astia_usb_part})
    elseif(_astia_usb_name STREQUAL "ehci")
        set(ASTIA_USB_EHCI_OBJECT ${_astia_usb_part})
    elseif(_astia_usb_name STREQUAL "ohci")
        set(ASTIA_USB_OHCI_OBJECT ${_astia_usb_part})
    elseif(_astia_usb_name STREQUAL "uhci")
        set(ASTIA_USB_UHCI_OBJECT ${_astia_usb_part})
    endif()
endforeach()

add_custom_command(
        OUTPUT ${ASTIA_USB_OBJECT}
        COMMAND ${CMAKE_LINKER} -r ${ASTIA_USB_OBJECTS} -o ${ASTIA_USB_OBJECT}
        DEPENDS ${ASTIA_USB_OBJECTS}
        COMMENT "Linking USB loadable module"
        VERBATIM)

add_custom_target(usb_module ALL DEPENDS ${ASTIA_USB_OBJECT})

# OHCI QEMU harness module: identical drivers, but module_main skips the EHCI
# probe so the companion ports stay routed to OHCI.  The EHCI driver claims
# every port it starts with CONFIGFLAG=1, so a shared module would leave OHCI
# without devices.
set(ASTIA_USB_OHCI_TEST_XHCI_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/xhci.ohci-test.o)
astia_add_module_object(
        OUTPUT ${ASTIA_USB_OHCI_TEST_XHCI_OBJECT}
        SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/xhci.cpp
        COMPILE_OPTIONS
                -DASTIA_USB_OHCI_TEST=1
                -std=c++20 -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie
                -fno-exceptions -fno-rtti -fno-threadsafe-statics
                -fno-stack-protector -fno-omit-frame-pointer ${ASTIA_MODULE_ARCH_FLAGS}
                -fno-asynchronous-unwind-tables -fno-use-cxa-atexit
                -DASTIA_MODULE_ET_REL=1 ${ASTIA_USB_PLATFORM_FLAGS}
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/usb_protocol.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/xhci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ehci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ohci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/uhci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/usb_toggle.hpp
                ${ASTIA_USB_ABI_HEADERS}
        COMMENT "Compiling USB OHCI harness entry")

set(ASTIA_USB_OHCI_TEST_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/usb-ohci-test.km)
add_custom_command(
        OUTPUT ${ASTIA_USB_OHCI_TEST_OBJECT}
        COMMAND ${CMAKE_LINKER} -r
                ${ASTIA_USB_OHCI_TEST_XHCI_OBJECT}
                ${ASTIA_USB_EHCI_OBJECT}
                ${ASTIA_USB_OHCI_OBJECT}
                ${ASTIA_USB_UHCI_OBJECT}
                -o ${ASTIA_USB_OHCI_TEST_OBJECT}
        DEPENDS ${ASTIA_USB_OHCI_TEST_XHCI_OBJECT}
                ${ASTIA_USB_EHCI_OBJECT}
                ${ASTIA_USB_OHCI_OBJECT}
                ${ASTIA_USB_UHCI_OBJECT}
        COMMENT "Linking USB OHCI harness module"
        VERBATIM)

add_custom_target(usb_ohci_test_module DEPENDS ${ASTIA_USB_OHCI_TEST_OBJECT})

# UHCI QEMU keyboard module: the same drivers, but the UHCI host stays in its
# probe for one bounded poll window so the timer-driven interrupt endpoint can
# run before the runtime fixture exits.  Production code has no such wait.
set(ASTIA_USB_UHCI_TEST_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/uhci.qemu-test.o)
astia_add_module_object(
        OUTPUT ${ASTIA_USB_UHCI_TEST_OBJECT}
        SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/uhci.cpp
        COMPILE_OPTIONS
                -DASTIA_UHCI_QEMU_TEST=1
                -std=c++20 -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie
                -fno-exceptions -fno-rtti -fno-threadsafe-statics
                -fno-stack-protector -fno-omit-frame-pointer ${ASTIA_MODULE_ARCH_FLAGS}
                -fno-asynchronous-unwind-tables -fno-use-cxa-atexit
                -DASTIA_MODULE_ET_REL=1 ${ASTIA_USB_PLATFORM_FLAGS}
                ${ASTIA_USB_PLATFORM_INCLUDES}
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/usb_protocol.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rndis.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ncm.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ecm.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/xhci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ehci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ohci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/uhci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/usb_toggle.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/mmio_width.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/mapping.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/usb_bus.hpp
                ${ASTIA_USB_ABI_HEADERS}
        COMMENT "Compiling USB UHCI QEMU test driver")

set(ASTIA_USB_UHCI_TEST_MODULE ${CMAKE_CURRENT_BINARY_DIR}/usb-uhci-test.km)
add_custom_command(
        OUTPUT ${ASTIA_USB_UHCI_TEST_MODULE}
        COMMAND ${CMAKE_LINKER} -r
                ${ASTIA_USB_XHCI_OBJECT}
                ${ASTIA_USB_EHCI_OBJECT}
                ${ASTIA_USB_OHCI_OBJECT}
                ${ASTIA_USB_UHCI_TEST_OBJECT}
                -o ${ASTIA_USB_UHCI_TEST_MODULE}
        DEPENDS ${ASTIA_USB_XHCI_OBJECT}
                ${ASTIA_USB_EHCI_OBJECT}
                ${ASTIA_USB_OHCI_OBJECT}
                ${ASTIA_USB_UHCI_TEST_OBJECT}
        COMMENT "Linking USB UHCI QEMU test module"
        VERBATIM)
add_custom_target(usb_uhci_test_module DEPENDS ${ASTIA_USB_UHCI_TEST_MODULE})


set(ASTIA_USB_FAILURE_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/usb-failure.km)
astia_add_module_object(
        OUTPUT ${ASTIA_USB_FAILURE_OBJECT}
        SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/xhci.cpp
        COMPILE_OPTIONS
                -DASTIA_USB_TEST_BAR_MAP_FAILURE=1
                -std=c++20 -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie
                -fno-exceptions -fno-rtti -fno-threadsafe-statics
                -fno-stack-protector -fno-omit-frame-pointer ${ASTIA_MODULE_ARCH_FLAGS}
                -fno-asynchronous-unwind-tables
                -DASTIA_MODULE_ET_REL=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${CMAKE_CURRENT_SOURCE_DIR}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/usb_protocol.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rndis.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ncm.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/xhci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/uhci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/usb_toggle.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/mmio_width.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/mapping.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/usb_bus.hpp
                ${ASTIA_USB_ABI_HEADERS}
        COMMENT "Compiling USB xHCI rollback test module")
add_custom_target(usb_failure_module DEPENDS ${ASTIA_USB_FAILURE_OBJECT})

astia_add_host_unit(
        OUTPUT ${ASTIA_USB_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${CMAKE_CURRENT_SOURCE_DIR}
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/usb_protocol_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/usb_protocol.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rndis.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ncm.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/xhci.hpp)

add_custom_target(usb_unit_target ALL DEPENDS ${ASTIA_USB_UNIT})

astia_add_host_unit(
        OUTPUT ${ASTIA_USB_ENUMERATION_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${CMAKE_CURRENT_SOURCE_DIR}
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/xhci_enumeration_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/usb_protocol.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/xhci.hpp)

add_custom_target(usb_enumeration_unit_target ALL DEPENDS ${ASTIA_USB_ENUMERATION_UNIT})

astia_add_host_unit(
        OUTPUT ${ASTIA_USB_DMA_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -fno-rtti -ffunction-sections -fdata-sections
                -I${CMAKE_CURRENT_SOURCE_DIR}
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -DASTIA_HOST_TEST=1
                
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/xhci_dma_test.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/input/device.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/input/keymap.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        LINK_OPTIONS -Wl,--gc-sections
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/xhci_test_support.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/xhci.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/usb_protocol.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rndis.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/ncm.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/xhci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/mmio_width.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/proc/thread.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/hw/pci.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/input/device.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/input/event.hpp
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/input/key.hpp)

add_custom_target(usb_dma_unit_target ALL DEPENDS ${ASTIA_USB_DMA_UNIT})

astia_add_host_unit(
        OUTPUT ${ASTIA_USB_MMIO_WIDTH_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${CMAKE_CURRENT_SOURCE_DIR}
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/mmio_width_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/mmio_width.hpp)

add_custom_target(usb_mmio_width_unit_target ALL DEPENDS ${ASTIA_USB_MMIO_WIDTH_UNIT})
add_dependencies(usb_unit_target usb_mmio_width_unit_target)

set(ASTIA_USB_EHCI_UNIT ${CMAKE_CURRENT_BINARY_DIR}/usb_ehci_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_USB_EHCI_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/ehci_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/ehci.hpp)

add_custom_target(usb_ehci_unit_target ALL DEPENDS ${ASTIA_USB_EHCI_UNIT})

set(ASTIA_USB_MUSB_UNIT ${CMAKE_CURRENT_BINARY_DIR}/usb_musb_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_USB_MUSB_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -DASTIA_MUSB_HOST_TEST=1
                -I${CMAKE_CURRENT_SOURCE_DIR}
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/musb_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/musb.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/musb.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/musb_test.cpp)

add_custom_target(usb_musb_unit_target ALL DEPENDS ${ASTIA_USB_MUSB_UNIT})

set(ASTIA_USB_OHCI_UNIT ${CMAKE_CURRENT_BINARY_DIR}/usb_ohci_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_USB_OHCI_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/ohci_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/ohci.hpp)

add_custom_target(usb_ohci_unit_target ALL DEPENDS ${ASTIA_USB_OHCI_UNIT})

set(ASTIA_USB_OHCI_TRANSFER_UNIT ${CMAKE_CURRENT_BINARY_DIR}/usb_ohci_transfer_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_USB_OHCI_TRANSFER_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/ohci_transfer_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/ohci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/usb_toggle.hpp)

add_custom_target(usb_ohci_transfer_unit_target ALL DEPENDS ${ASTIA_USB_OHCI_TRANSFER_UNIT})

set(ASTIA_USB_UHCI_UNIT ${CMAKE_CURRENT_BINARY_DIR}/usb_uhci_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_USB_UHCI_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/uhci_test.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/uhci.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/usb_toggle.hpp)

add_custom_target(usb_uhci_unit_target ALL DEPENDS ${ASTIA_USB_UHCI_UNIT})

find_program(ASTIA_USB_QEMU qemu-system-x86_64)
find_program(ASTIA_USB_CPIO cpio)
find_program(ASTIA_USB_GRUB_FILE grub-file)
find_program(ASTIA_USB_GRUB_MKRESCUE grub-mkrescue)

set(ASTIA_USB_KEYBOARD_ISO ${CMAKE_CURRENT_BINARY_DIR}/astia-usb-keyboard.iso)

if(ASTIA_USB_CPIO AND ASTIA_USB_GRUB_FILE AND ASTIA_USB_GRUB_MKRESCUE
        AND TARGET astiakrn_runtime)
    add_custom_command(
            OUTPUT ${ASTIA_USB_KEYBOARD_ISO}
            COMMAND ${CMAKE_COMMAND} -E env
                    BUILD=${CMAKE_CURRENT_BINARY_DIR}
                    ISO=${ASTIA_USB_KEYBOARD_ISO}
                    KERNEL=$<TARGET_FILE:astiakrn_runtime>
                    MODULE=${ASTIA_USB_OBJECT}
                    SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
                    INCLUDE_DIR=${ASTIA_KERNEL_SOURCE_DIR}/include
                    ARCH_INCLUDE_DIR=${ASTIA_ARCH_INCLUDE_DIR}
                    CC=${CMAKE_C_COMPILER}
                    CPIO=${ASTIA_USB_CPIO}
                    GRUB_FILE=${ASTIA_USB_GRUB_FILE}
                    GRUB_MKRESCUE=${ASTIA_USB_GRUB_MKRESCUE}
                    sh ${CMAKE_CURRENT_SOURCE_DIR}/make-keyboard-iso.sh
            DEPENDS ${ASTIA_USB_OBJECT}
                    ${CMAKE_CURRENT_SOURCE_DIR}/make-keyboard-iso.sh
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/usb_ttv0_probe.c
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/usb_noop.c
                    astiakrn_runtime
            COMMENT "Building USB keyboard boot ISO"
            VERBATIM)
    add_custom_target(astia_usb_keyboard_iso ALL DEPENDS ${ASTIA_USB_KEYBOARD_ISO})
endif()

if(ASTIA_BUILD_TESTS)
    add_test(NAME usb_protocol_unit COMMAND ${ASTIA_USB_UNIT})
    astia_append_test_label("module;usb;xhci;host;deterministic")
    astia_add_test_label(usb_protocol_unit "sanitizer-host")
    add_test(NAME usb_enumeration_unit COMMAND ${ASTIA_USB_ENUMERATION_UNIT})
    astia_add_test_label(usb_enumeration_unit
            "module;usb;xhci;host;deterministic")
    astia_add_test_label(usb_enumeration_unit "sanitizer-host")
    add_test(NAME usb_dma_unit COMMAND ${ASTIA_USB_DMA_UNIT})
    astia_add_test_label(usb_dma_unit "module;usb;xhci;host;deterministic")
    astia_add_test_label(usb_dma_unit "sanitizer-host")
    add_test(NAME usb_mmio_width_unit COMMAND ${ASTIA_USB_MMIO_WIDTH_UNIT})
    astia_add_test_label(usb_mmio_width_unit "module;usb;xhci;host;deterministic")
    astia_add_test_label(usb_mmio_width_unit "sanitizer-host")
    add_test(NAME usb_ehci_unit COMMAND ${ASTIA_USB_EHCI_UNIT})
    astia_add_test_label(usb_ehci_unit "module;usb;ehci;host;deterministic")
    astia_add_test_label(usb_ehci_unit "sanitizer-host")
    add_test(NAME usb_musb_unit COMMAND ${ASTIA_USB_MUSB_UNIT})
    astia_add_test_label(usb_musb_unit "module;usb;musb;host;deterministic")
    astia_add_test_label(usb_musb_unit "sanitizer-host")
    add_test(NAME usb_ohci_unit COMMAND ${ASTIA_USB_OHCI_UNIT})
    astia_add_test_label(usb_ohci_unit "module;usb;ohci;host;deterministic")
    astia_add_test_label(usb_ohci_unit "sanitizer-host")
    add_test(NAME usb_ohci_transfer_unit COMMAND ${ASTIA_USB_OHCI_TRANSFER_UNIT})
    astia_add_test_label(usb_ohci_transfer_unit
            "module;usb;ohci;host;deterministic")
    astia_add_test_label(usb_ohci_transfer_unit "sanitizer-host")
    add_test(NAME usb_uhci_unit COMMAND ${ASTIA_USB_UHCI_UNIT})
    astia_add_test_label(usb_uhci_unit "module;usb;uhci;host;deterministic")
    astia_add_test_label(usb_uhci_unit "sanitizer-host")
    add_test(NAME usb_xhci_probe_stack_usage
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/probe_stack_usage.py
                    ${ASTIA_USB_OBJECT})
    set_tests_properties(usb_xhci_probe_stack_usage PROPERTIES
            LABELS "module;usb;xhci;host;deterministic"
            FIXTURES_REQUIRED usb-module-artifacts)
    astia_add_test_label(usb_xhci_probe_stack_usage "sanitizer-host-support")
    add_test(NAME usb_module_prepare
            COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
                    --target usb_module)
    set_tests_properties(usb_module_prepare PROPERTIES
            LABELS "build;module;usb;xhci;deterministic"
            FIXTURES_SETUP usb-module-artifacts
            RESOURCE_LOCK astia-build-tree
            TIMEOUT 300)
    astia_add_test_label(usb_module_prepare "sanitizer-host-support")
    add_test(NAME usb_xhci_stop_quarantine_policy
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/stop_quarantine_policy.py
                    ${CMAKE_CURRENT_SOURCE_DIR}/xhci.cpp)
    set_tests_properties(usb_xhci_stop_quarantine_policy PROPERTIES
            LABELS "module;usb;xhci;host;deterministic")
    astia_add_test_label(usb_xhci_stop_quarantine_policy "sanitizer-host-support")
    if(ASTIA_MODULE_QEMU)
        add_test(NAME usb_uhci_qemu_enumeration
                COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-uhci-qemu.sh)
        set_tests_properties(usb_uhci_qemu_enumeration PROPERTIES
                LABELS "module;usb;uhci;qemu;deterministic"
                ENVIRONMENT "ASTIA_TEST_BUILD=${CMAKE_BINARY_DIR};ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/usb-artifacts;ASTIA_USB_MODULE_TARGET=usb_uhci_test_module;ASTIA_USB_MODULE=${ASTIA_USB_UHCI_TEST_MODULE}"
                FIXTURES_REQUIRED astia-qemu-artifacts
                RESOURCE_LOCK "astia-qemu;astia-build-tree")
        add_test(NAME usb_uhci_qemu_storage
                COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-uhci-qemu.sh)
        set_tests_properties(usb_uhci_qemu_storage PROPERTIES
                LABELS "module;usb;uhci;storage;qemu;deterministic"
                ENVIRONMENT "ASTIA_TEST_BUILD=${CMAKE_BINARY_DIR};ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/usb-artifacts;ASTIA_UHCI_TEST=storage;ASTIA_USB_MODULE_TARGET=usb_uhci_test_module;ASTIA_USB_MODULE=${ASTIA_USB_UHCI_TEST_MODULE}"
                FIXTURES_REQUIRED astia-qemu-artifacts
                RESOURCE_LOCK "astia-qemu;astia-build-tree")
        add_test(NAME usb_ehci_qemu_pci
                COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-uhci-qemu.sh)
        set_tests_properties(usb_ehci_qemu_pci PROPERTIES
                LABELS "module;usb;ehci;pci;qemu;deterministic"
                ENVIRONMENT "ASTIA_TEST_BUILD=${CMAKE_BINARY_DIR};ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/usb-artifacts;ASTIA_UHCI_TEST=ehci"
                FIXTURES_REQUIRED astia-qemu-artifacts
                RESOURCE_LOCK "astia-qemu;astia-build-tree")
        add_test(NAME usb_xhci_qemu_enumeration
                COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu.sh)
        set_tests_properties(usb_xhci_qemu_enumeration PROPERTIES
                LABELS "module;usb;xhci;qemu;deterministic"
                ENVIRONMENT "ASTIA_TEST_BUILD=${CMAKE_BINARY_DIR};ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/usb-artifacts"
                FIXTURES_REQUIRED astia-qemu-artifacts
                RESOURCE_LOCK "astia-qemu;astia-build-tree")
        add_test(NAME usb_xhci_qemu_rollback
                COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu.sh)
        set_tests_properties(usb_xhci_qemu_rollback PROPERTIES
                LABELS "module;usb;xhci;qemu;deterministic"
                ENVIRONMENT
                "ASTIA_TEST_BUILD=${CMAKE_BINARY_DIR};ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/usb-artifacts;ASTIA_USB_ROLLBACK_TEST=1;ASTIA_USB_MODULE=${CMAKE_CURRENT_BINARY_DIR}/usb-failure.km;ASTIA_USB_MODULE_TARGET=usb_failure_module"
                FIXTURES_REQUIRED astia-qemu-artifacts
                RESOURCE_LOCK "astia-qemu;astia-build-tree")
        if(ASTIA_USB_QEMU AND TARGET astia_usb_keyboard_iso)
            add_test(NAME usb_keyboard_prepare
                    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
                            --target astia_usb_keyboard_iso)
            set_tests_properties(usb_keyboard_prepare PROPERTIES
                    LABELS "build;module;usb;xhci;hid;keyboard;deterministic"
                    FIXTURES_SETUP usb-keyboard-artifacts
                    RESOURCE_LOCK astia-build-tree
                    TIMEOUT 300)
            add_test(NAME usb_keyboard_qemu
                    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-keyboard-qemu.sh
                            ${ASTIA_USB_QEMU}
                            ${ASTIA_USB_KEYBOARD_ISO}
                            ${CMAKE_CURRENT_BINARY_DIR}/usb-keyboard-serial.log)
            set_tests_properties(usb_keyboard_qemu PROPERTIES
                    LABELS "module;usb;xhci;hid;keyboard;ttv0;qemu;deterministic"
                    TIMEOUT 120
                    FIXTURES_REQUIRED "astia-qemu-artifacts;usb-keyboard-artifacts"
                    RESOURCE_LOCK "astia-qemu;astia-build-tree")
        endif()
    endif()
endif()

add_custom_target(usb_qemu_capability_smoke
        COMMAND ${CMAKE_COMMAND} -E env
                ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/usb-artifacts
                ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu.sh
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        VERBATIM)

add_custom_target(usb_qemu_keyboard_vga_smoke
        COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-keyboard-vga-smoke.sh
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        VERBATIM)

add_custom_target(usb_qemu_uhci_smoke
        COMMAND ${CMAKE_COMMAND} -E env
                ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/usb-artifacts
                ${CMAKE_CURRENT_SOURCE_DIR}/run-uhci-qemu.sh
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        VERBATIM)

add_custom_target(usb_qemu_enumeration_smoke
        COMMAND ${CMAKE_COMMAND} -E env
                ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/usb-artifacts
                ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu.sh
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        VERBATIM)
