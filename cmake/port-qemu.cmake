# Per-port QEMU recipe for the boot tests.
#
#   include(cmake/port-qemu.cmake)
#   port_qemu_load(x86_64-pc)
#   ... ${PORT_QEMU_TIMEOUT} ...
#
# Reads cmake/port-qemu.conf - the same file scripts/port-qemu.sh loads for the
# smoke scripts - so a port's QEMU binary, memory, timeout and machine
# arguments have one definition.  Sets PORT_QEMU, PORT_QEMU_MEMORY,
# PORT_QEMU_TIMEOUT and PORT_QEMU_MACHINE in the caller's scope.
# Resolved once, at include time: inside a function CMAKE_CURRENT_LIST_DIR is
# the CALLER's directory (port_qemu_load is called from tests/CMakeLists.txt).
if(ASTIA_PORT_QEMU_CONF)
    set(_port_qemu_conf "${ASTIA_PORT_QEMU_CONF}")
else()
    set(_port_qemu_conf "${CMAKE_CURRENT_LIST_DIR}/port-qemu.conf")
endif()

function(port_qemu_load port)
    file(STRINGS "${_port_qemu_conf}" lines)

    foreach(line IN LISTS lines)
        if(line MATCHES "^#" OR line STREQUAL "")
            continue()
        endif()

        string(REPLACE "|" ";" fields "${line}")
        list(GET fields 0 name)

        if(NOT name STREQUAL port)
            continue()
        endif()

        list(GET fields 1 qemu)
        list(GET fields 2 memory)
        list(GET fields 3 timeout)
        list(GET fields 4 machine)

        set(PORT_QEMU "${qemu}" PARENT_SCOPE)
        set(PORT_QEMU_MEMORY "${memory}" PARENT_SCOPE)
        set(PORT_QEMU_TIMEOUT "${timeout}" PARENT_SCOPE)
        set(PORT_QEMU_MACHINE "${machine}" PARENT_SCOPE)

        return()
    endforeach()

    message(FATAL_ERROR "no QEMU recipe for port ${port} in cmake/port-qemu.conf")
endfunction()
