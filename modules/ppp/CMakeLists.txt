# PPP module scaffold.

set(ASTIA_PPP_SOURCES
        module_main.cpp
        netlink.cpp
        session.cpp
        device.cpp
        control.cpp
        link.cpp
        hdlc.cpp
        tty.cpp)

set(ASTIA_PPP_LOCAL_HEADERS
        ${CMAKE_CURRENT_SOURCE_DIR}/control.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/device.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/hdlc.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/link.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/netlink.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/protocol.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/serial.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/session.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tty.hpp)

set(ASTIA_PPP_ABI_HEADERS
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/api/ppp.h
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/api/errno.h
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/cancellation.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/spinlock.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs/device_node.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs/file.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/log.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/shptr.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netdev.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netlink.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/route.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/proc/thread.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/span.hpp)

set(ASTIA_PPP_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/ppp.km)
set(ASTIA_PPP_OBJECTS)

foreach(_astia_ppp_source IN LISTS ASTIA_PPP_SOURCES)
    string(REPLACE "/" "_" _astia_ppp_name "${_astia_ppp_source}")
    string(REPLACE ".cpp" "" _astia_ppp_name "${_astia_ppp_name}")
    set(_astia_ppp_object ${CMAKE_CURRENT_BINARY_DIR}/${_astia_ppp_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_astia_ppp_object}
            SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/${_astia_ppp_source}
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
            DEPENDS ${ASTIA_PPP_ABI_HEADERS}
                    ${ASTIA_PPP_LOCAL_HEADERS}
            COMMENT "Compiling PPP module ${_astia_ppp_source}")
    list(APPEND ASTIA_PPP_OBJECTS ${_astia_ppp_object})
endforeach()

add_custom_command(
        OUTPUT ${ASTIA_PPP_OBJECT}
        COMMAND ${CMAKE_CXX_COMPILER} -nostdlib -r ${ASTIA_PPP_OBJECTS}
                -o ${ASTIA_PPP_OBJECT}
        DEPENDS ${ASTIA_PPP_OBJECTS}
        COMMENT "Linking PPP loadable module"
        VERBATIM)

add_custom_target(ppp_module ALL DEPENDS ${ASTIA_PPP_OBJECT})

set(ASTIA_PPP_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_unit)
set(ASTIA_PPP_LINK_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_link_unit)
set(ASTIA_PPP_CONTROL_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_control_unit)
set(ASTIA_PPP_DEVICE_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_device_unit)
set(ASTIA_PPP_TTY_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_tty_unit)
set(ASTIA_PPP_SESSION_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_session_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_PPP_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -DASTIA_HOST_TEST=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/hdlc_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/hdlc.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/freestanding_new.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/hdlc.hpp
        COMMENT "Building the PPP HDLC host unit")

astia_add_host_unit(
        OUTPUT ${ASTIA_PPP_LINK_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -DASTIA_HOST_TEST=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/link_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/link.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/hdlc.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/net/net.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/cpu_relax_host.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/interrupts_host.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/freestanding_new.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/link.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/hdlc.hpp
        COMMENT "Building the PPP link host unit")

astia_add_host_unit(
        OUTPUT ${ASTIA_PPP_CONTROL_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -DASTIA_HOST_TEST=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/control_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/control.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/freestanding_new.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/control.hpp
        COMMENT "Building the PPP control host unit")

astia_add_host_unit(
        OUTPUT ${ASTIA_PPP_DEVICE_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -DASTIA_HOST_TEST=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/device_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/device.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/control.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/link.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/hdlc.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/net/net.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/core_timer_stub.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/cpu_relax_host.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/interrupts_host.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/freestanding_new.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/device.hpp
        COMMENT "Building the PPP device host unit")

astia_add_host_unit(
        OUTPUT ${ASTIA_PPP_TTY_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -DASTIA_HOST_TEST=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/tty_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tty.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/file.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/io/request_queue.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/cpu_relax_host.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/interrupts_host.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/freestanding_new.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tty.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/serial.hpp
        COMMENT "Building the PPP tty host unit")

astia_add_host_unit(
        OUTPUT ${ASTIA_PPP_SESSION_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -DASTIA_HOST_TEST=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/session.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/device.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/control.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/link.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/hdlc.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tty.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/net/net.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/file.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/io/request_queue.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/core_timer_stub.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/cpu_relax_host.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/interrupts_host.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/freestanding_new.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/session.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/device.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/link.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/serial.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tty.hpp
        COMMENT "Building the PPP session host unit")

add_custom_target(ppp_unit_target ALL DEPENDS ${ASTIA_PPP_UNIT})
add_custom_target(ppp_link_unit_target ALL DEPENDS ${ASTIA_PPP_LINK_UNIT})
add_custom_target(ppp_control_unit_target ALL DEPENDS ${ASTIA_PPP_CONTROL_UNIT})
add_custom_target(ppp_device_unit_target ALL DEPENDS ${ASTIA_PPP_DEVICE_UNIT})
add_custom_target(ppp_tty_unit_target ALL DEPENDS ${ASTIA_PPP_TTY_UNIT})
add_custom_target(ppp_session_unit_target ALL DEPENDS ${ASTIA_PPP_SESSION_UNIT})

if(ASTIA_BUILD_TESTS)
    add_test(NAME ppp_hdlc_unit COMMAND ${ASTIA_PPP_UNIT})
    astia_add_test_label(ppp_hdlc_unit "module;ppp;host;deterministic")
    astia_add_test_label(ppp_hdlc_unit "sanitizer-host")

    add_test(NAME ppp_link_unit COMMAND ${ASTIA_PPP_LINK_UNIT})
    astia_add_test_label(ppp_link_unit "module;ppp;host;deterministic")
    astia_add_test_label(ppp_link_unit "sanitizer-host")

    add_test(NAME ppp_control_unit COMMAND ${ASTIA_PPP_CONTROL_UNIT})
    astia_add_test_label(ppp_control_unit "module;ppp;host;deterministic")
    astia_add_test_label(ppp_control_unit "sanitizer-host")

    add_test(NAME ppp_device_unit COMMAND ${ASTIA_PPP_DEVICE_UNIT})
    astia_add_test_label(ppp_device_unit "module;ppp;host;deterministic")
    astia_add_test_label(ppp_device_unit "sanitizer-host")

    add_test(NAME ppp_tty_unit COMMAND ${ASTIA_PPP_TTY_UNIT})
    astia_add_test_label(ppp_tty_unit "module;ppp;host;deterministic")
    astia_add_test_label(ppp_tty_unit "sanitizer-host")

    add_test(NAME ppp_session_unit COMMAND ${ASTIA_PPP_SESSION_UNIT})
    astia_add_test_label(ppp_session_unit "module;ppp;host;deterministic")
    astia_add_test_label(ppp_session_unit "sanitizer-host")
endif()

if(ASTIA_BUILD_TESTS AND ASTIA_MODULE_QEMU)
    add_test(NAME ppp_qemu_module_load
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu-load.sh)
    set_tests_properties(ppp_qemu_module_load
                         PROPERTIES LABELS "module;ppp;qemu;deterministic"
                         ENVIRONMENT "ASTIA_TEST_BUILD=${CMAKE_BINARY_DIR};ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/ppp-artifacts"
                         FIXTURES_REQUIRED astia-qemu-artifacts
                         RESOURCE_LOCK astia-qemu)
endif()
