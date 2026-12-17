# PPP module scaffold.

set(ASTIA_PPP_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_unit)
set(ASTIA_PPP_LINK_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_link_unit)
set(ASTIA_PPP_CONTROL_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_control_unit)
set(ASTIA_PPP_DEVICE_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_device_unit)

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

add_custom_target(ppp_unit_target ALL DEPENDS ${ASTIA_PPP_UNIT})
add_custom_target(ppp_link_unit_target ALL DEPENDS ${ASTIA_PPP_LINK_UNIT})
add_custom_target(ppp_control_unit_target ALL DEPENDS ${ASTIA_PPP_CONTROL_UNIT})
add_custom_target(ppp_device_unit_target ALL DEPENDS ${ASTIA_PPP_DEVICE_UNIT})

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
endif()
