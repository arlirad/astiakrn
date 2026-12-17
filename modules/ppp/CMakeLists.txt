# PPP module scaffold.

set(ASTIA_PPP_UNIT ${CMAKE_CURRENT_BINARY_DIR}/ppp_unit)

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
        COMMENT "Building the PPP host unit")

add_custom_target(ppp_unit_target ALL DEPENDS ${ASTIA_PPP_UNIT})

if(ASTIA_BUILD_TESTS)
    add_test(NAME ppp_hdlc_unit COMMAND ${ASTIA_PPP_UNIT})
    astia_add_test_label(ppp_hdlc_unit "module;ppp;host;deterministic")
    astia_add_test_label(ppp_hdlc_unit "sanitizer-host")
endif()
