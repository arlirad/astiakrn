# Ethernet layer module.

set(ASTIA_ETH_SOURCES
        eth.cpp
        link/link.cpp
        link/driver.cpp)

set(ASTIA_ETH_LOCAL_HEADERS
        ${CMAKE_CURRENT_SOURCE_DIR}/link/link.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/link/driver.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/headers/ethernet.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/types/ethertype.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/types/mac.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/mapping.hpp)

set(ASTIA_ETH_ABI_HEADERS
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/error.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/log.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/dma_buffer.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/shptr.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/address.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/header.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/link.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/types.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/bus.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/builder.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/netdev.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/driver.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/net/protocol.hpp)

set(ASTIA_ETH_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/eth.km)
set(ASTIA_ETH_OBJECTS)

foreach(_astia_eth_source IN LISTS ASTIA_ETH_SOURCES)
    get_filename_component(_astia_eth_name ${_astia_eth_source} NAME_WE)
    set(_astia_eth_object ${CMAKE_CURRENT_BINARY_DIR}/${_astia_eth_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_astia_eth_object}
            SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/${_astia_eth_source}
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
                    -I${CMAKE_CURRENT_SOURCE_DIR}/link
            DEPENDS ${ASTIA_ETH_ABI_HEADERS}
                    ${ASTIA_ETH_LOCAL_HEADERS}
            COMMENT "Compiling Ethernet module ${_astia_eth_source}")
    list(APPEND ASTIA_ETH_OBJECTS ${_astia_eth_object})
endforeach()

add_custom_command(
        OUTPUT ${ASTIA_ETH_OBJECT}
        COMMAND ${CMAKE_CXX_COMPILER} -nostdlib -r ${ASTIA_ETH_OBJECTS}
                -o ${ASTIA_ETH_OBJECT}
        DEPENDS ${ASTIA_ETH_OBJECTS}
        COMMENT "Linking Ethernet loadable module"
        VERBATIM)

add_custom_target(eth_module ALL DEPENDS ${ASTIA_ETH_OBJECT})

set(ASTIA_ETH_UNIT ${CMAKE_CURRENT_BINARY_DIR}/eth_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_ETH_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -DASTIA_HOST_TEST=1
                -Wall -Wextra -Werror -pedantic
                -pthread
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                
                -I${ASTIA_KERNEL_SOURCE_DIR}/tests
                -I${CMAKE_CURRENT_SOURCE_DIR}/link
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/eth_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/link/link.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/link/driver.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/net/net.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/cpu_relax_host.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/interrupts_host.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/freestanding_new.cpp
        LINK_OPTIONS -pthread
        DEPENDS ${ASTIA_ETH_ABI_HEADERS}
                ${ASTIA_ETH_LOCAL_HEADERS})

add_custom_target(eth_unit_target ALL DEPENDS ${ASTIA_ETH_UNIT})

if(ASTIA_BUILD_TESTS)
    add_test(NAME eth_unit COMMAND ${ASTIA_ETH_UNIT})
    astia_add_test_label(eth_unit "module;eth;host;deterministic;bind")
    astia_add_test_label(eth_unit "sanitizer-host")
endif()
