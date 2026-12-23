# Intel 8265 Wi-Fi driver (iwlwifi).
#
# The PCIe transport is not wired yet: for now this builds the firmware TLV
# parser and its host unit.

set(ASTIA_INTEL8265_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/firmware_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/firmware.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/firmware.hpp)

add_custom_target(intel8265_unit_target ALL DEPENDS ${ASTIA_INTEL8265_UNIT})

set(ASTIA_INTEL8265_TRANSPORT_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_transport_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_TRANSPORT_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/transport_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/platform.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/registers.hpp)

add_custom_target(intel8265_transport_unit_target ALL
        DEPENDS ${ASTIA_INTEL8265_TRANSPORT_UNIT})

set(ASTIA_INTEL8265_LOADER_UNIT
        ${CMAKE_CURRENT_BINARY_DIR}/intel8265_firmware_loader_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_LOADER_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/firmware_loader_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/firmware_loader.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/firmware_loader.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/firmware.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/platform.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_platform.hpp)

add_custom_target(intel8265_firmware_loader_unit_target ALL
        DEPENDS ${ASTIA_INTEL8265_LOADER_UNIT})

set(ASTIA_INTEL8265_RX_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_rx_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_RX_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/rx_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rx.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rx.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/platform.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_platform.hpp)

add_custom_target(intel8265_rx_unit_target ALL DEPENDS ${ASTIA_INTEL8265_RX_UNIT})

set(ASTIA_INTEL8265_TX_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_tx_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_TX_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/tx_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tx.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tx.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/platform.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_platform.hpp)

add_custom_target(intel8265_tx_unit_target ALL DEPENDS ${ASTIA_INTEL8265_TX_UNIT})

set(ASTIA_INTEL8265_ALIVE_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_alive_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_ALIVE_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/alive_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/alive.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/alive.hpp)

add_custom_target(intel8265_alive_unit_target ALL DEPENDS ${ASTIA_INTEL8265_ALIVE_UNIT})

set(ASTIA_INTEL8265_MVM_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_mvm_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_MVM_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/mvm_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/mvm.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/mvm.hpp)

add_custom_target(intel8265_mvm_unit_target ALL DEPENDS ${ASTIA_INTEL8265_MVM_UNIT})

if(ASTIA_BUILD_TESTS)
    add_test(NAME intel8265_unit COMMAND ${ASTIA_INTEL8265_UNIT})
    astia_add_test_label(intel8265_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_unit "sanitizer-host")

    add_test(NAME intel8265_transport_unit
            COMMAND ${ASTIA_INTEL8265_TRANSPORT_UNIT})
    astia_add_test_label(intel8265_transport_unit
            "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_transport_unit "sanitizer-host")

    add_test(NAME intel8265_firmware_loader_unit
            COMMAND ${ASTIA_INTEL8265_LOADER_UNIT})
    astia_add_test_label(intel8265_firmware_loader_unit
            "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_firmware_loader_unit "sanitizer-host")

    add_test(NAME intel8265_rx_unit COMMAND ${ASTIA_INTEL8265_RX_UNIT})
    astia_add_test_label(intel8265_rx_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_rx_unit "sanitizer-host")

    add_test(NAME intel8265_tx_unit COMMAND ${ASTIA_INTEL8265_TX_UNIT})
    astia_add_test_label(intel8265_tx_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_tx_unit "sanitizer-host")

    add_test(NAME intel8265_alive_unit COMMAND ${ASTIA_INTEL8265_ALIVE_UNIT})
    astia_add_test_label(intel8265_alive_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_alive_unit "sanitizer-host")

    add_test(NAME intel8265_mvm_unit COMMAND ${ASTIA_INTEL8265_MVM_UNIT})
    astia_add_test_label(intel8265_mvm_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_mvm_unit "sanitizer-host")
endif()

# The PCI driver is compiled by a literal add_custom_command: the kernel
# toolchain does not define CMAKE_CXX_COMPILE_OBJECT for normal targets, and
# the changed-lines clang-tidy job classifies custom-command sources by
# scanning these blocks.  modules/wifi links the object into wifi.km.
set(ASTIA_INTEL8265_DRIVER_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/driver.module.o)

# The no-XMM rule is an x86 concern; ARM has no MMX/SSE register file and
# rejects the flags.  32-bit x86 keeps x87 for libc++ headers.
if(ARCH STREQUAL "x86_64")
    set(ASTIA_INTEL8265_REGISTER_FLAGS -mno-sse -mno-mmx -mgeneral-regs-only)
elseif(ARCH STREQUAL "i686")
    set(ASTIA_INTEL8265_REGISTER_FLAGS -mno-sse -mno-mmx)
else()
    set(ASTIA_INTEL8265_REGISTER_FLAGS "")
endif()

# CMAKE_CXX_FLAGS carries the port identity (--target, CPU flags): the
# object is kernel code for the same target as the kernel, not host code.
separate_arguments(ASTIA_INTEL8265_TARGET_FLAGS NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")

# Sanitizer instrumentation cannot cross the module boundary (astiakrn#1310):
# apply the same filter astia_add_module_object does.  -fno-sanitize=all is
# also repeated after the option lists below so a later option cannot
# re-enable it.
list(FILTER ASTIA_INTEL8265_TARGET_FLAGS EXCLUDE REGEX "^-f(no-)?sanitize")

add_custom_command(
        OUTPUT ${ASTIA_INTEL8265_DRIVER_OBJECT}
        COMMAND ${CMAKE_CXX_COMPILER} ${ASTIA_INTEL8265_TARGET_FLAGS}
                -std=c++20 -O2
                -ffreestanding -fno-builtin -fno-pic -fno-pie
                -fno-exceptions -fno-rtti -fno-threadsafe-statics
                -fno-stack-protector -fno-omit-frame-pointer ${ASTIA_MODULE_ARCH_FLAGS}
                -fno-asynchronous-unwind-tables
                -fno-use-cxa-atexit -DASTIA_MODULE_ET_REL=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR} -I${CMAKE_SOURCE_DIR}/modules/wifi
                ${ASTIA_INTEL8265_REGISTER_FLAGS}
                -fno-sanitize=all
                -c ${CMAKE_CURRENT_SOURCE_DIR}/driver.cpp
                -o ${ASTIA_INTEL8265_DRIVER_OBJECT}
                -MMD -MF ${ASTIA_INTEL8265_DRIVER_OBJECT}.d
                -MT ${ASTIA_INTEL8265_DRIVER_OBJECT}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/driver.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/driver.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/dma.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/firmware.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/firmware_loader.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/platform.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rx.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tx.hpp
        DEPFILE ${ASTIA_INTEL8265_DRIVER_OBJECT}.d
        COMMENT "Compiling Intel 8265 PCI driver"
        VERBATIM)

add_custom_target(intel8265_driver_object
        DEPENDS ${ASTIA_INTEL8265_DRIVER_OBJECT})

set(ASTIA_INTEL8265_DRIVER_OBJECT ${ASTIA_INTEL8265_DRIVER_OBJECT}
        PARENT_SCOPE)
