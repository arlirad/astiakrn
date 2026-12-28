if(DEFINED ASTIA_CTEST_CMAKE_INCLUDED)
    return()
endif()
set(ASTIA_CTEST_CMAKE_INCLUDED TRUE)

function(astia_count_registered_tests out_var directory)
    set(_astia_pending "${directory}")
    set(_astia_count 0)
    while(_astia_pending)
        list(POP_FRONT _astia_pending _astia_dir)
        get_property(_astia_tests DIRECTORY "${_astia_dir}" PROPERTY TESTS)
        if(_astia_tests)
            list(LENGTH _astia_tests _astia_test_count)
            math(EXPR _astia_count "${_astia_count} + ${_astia_test_count}")
        endif()
        get_property(_astia_subdirs DIRECTORY "${_astia_dir}" PROPERTY SUBDIRECTORIES)
        if(_astia_subdirs)
            list(APPEND _astia_pending ${_astia_subdirs})
        endif()
    endwhile()
    set(${out_var} "${_astia_count}" PARENT_SCOPE)
endfunction()

function(astia_report_test_subtree label directory)
    astia_count_registered_tests(_astia_subtree_count "${directory}")
    message(STATUS "Astia ${label}: ${_astia_subtree_count} test(s) registered")
    if(_astia_subtree_count EQUAL 0)
        message(WARNING
                "Astia ${label}: no CTest tests registered from ${directory}")
    endif()
endfunction()

function(astia_append_test_label label)
    get_property(_astia_tests DIRECTORY PROPERTY TESTS)
    foreach(_astia_test IN LISTS _astia_tests)
        get_property(_astia_labels TEST ${_astia_test} PROPERTY LABELS)
        if(_astia_labels)
            list(APPEND _astia_labels ${label})
        else()
            set(_astia_labels ${label})
        endif()
        list(REMOVE_DUPLICATES _astia_labels)
        set_tests_properties(${_astia_test}
                PROPERTIES LABELS "${_astia_labels}")
    endforeach()
endfunction()

function(astia_add_test_label name label)
    get_property(_astia_labels TEST ${name} PROPERTY LABELS)
    if(_astia_labels)
        list(APPEND _astia_labels ${label})
    else()
        set(_astia_labels ${label})
    endif()
    list(REMOVE_DUPLICATES _astia_labels)
    set_tests_properties(${name} PROPERTIES LABELS "${_astia_labels}")
endfunction()

function(astia_remove_test_label name label)
    get_property(_astia_labels TEST ${name} PROPERTY LABELS)
    list(REMOVE_ITEM _astia_labels ${label})
    set_tests_properties(${name} PROPERTIES LABELS "${_astia_labels}")
endfunction()

function(astia_apply_host_sanitizers target)
    if(ASTIA_HOST_SANITIZER_COMPILE_OPTIONS)
        target_compile_options(${target} PRIVATE
                ${ASTIA_HOST_SANITIZER_COMPILE_OPTIONS})
    endif()
    get_target_property(_astia_target_type ${target} TYPE)
    if(ASTIA_HOST_SANITIZER_LINK_OPTIONS AND
            (_astia_target_type STREQUAL "EXECUTABLE" OR
             _astia_target_type STREQUAL "SHARED_LIBRARY" OR
             _astia_target_type STREQUAL "MODULE_LIBRARY"))
        target_link_options(${target} PRIVATE
                ${ASTIA_HOST_SANITIZER_LINK_OPTIONS})
    endif()
endfunction()

# Register a test that boots the kernel under QEMU.  The properties that keep
# QEMU boots from overlapping (and that CI selects on) are attached here, so a
# boot test cannot be registered without them.
#
# An empty CMake list element does not survive cmake_parse_arguments, so a
# command argument that must be an empty string (run_boot_test.sh's "no initrd"
# slot) is written as ASTIA_NO_INITRD and expanded back to "" below.
function(astia_add_qemu_boot_test name)
    set(options)
    set(one_value_args TIMEOUT ENVIRONMENT FIXTURES_REQUIRED WORKING_DIRECTORY)
    set(multi_value_args COMMAND LABELS)
    cmake_parse_arguments(ASTIA_QEMU_BOOT "${options}" "${one_value_args}"
            "${multi_value_args}" ${ARGN})

    set(_astia_qemu_boot_code)
    set(_astia_qemu_boot_needs_empty FALSE)
    foreach (_astia_qemu_boot_arg IN LISTS ASTIA_QEMU_BOOT_COMMAND)
        if (_astia_qemu_boot_arg STREQUAL "ASTIA_NO_INITRD")
            set(_astia_qemu_boot_arg "")
            set(_astia_qemu_boot_needs_empty TRUE)
        endif ()
        string(REPLACE "\\" "\\\\" _astia_qemu_boot_arg
                "${_astia_qemu_boot_arg}")
        string(REPLACE "\"" "\\\"" _astia_qemu_boot_arg
                "${_astia_qemu_boot_arg}")
        string(APPEND _astia_qemu_boot_code " \"${_astia_qemu_boot_arg}\"")
    endforeach ()
    if (_astia_qemu_boot_needs_empty)
        cmake_language(EVAL CODE
                "add_test(NAME \"${name}\" COMMAND${_astia_qemu_boot_code})")
    else ()
        add_test(NAME ${name} COMMAND ${ASTIA_QEMU_BOOT_COMMAND})
    endif ()
    astia_add_test_label(${name} "boot;qemu")
    if (ASTIA_QEMU_BOOT_LABELS)
        astia_add_test_label(${name} "${ASTIA_QEMU_BOOT_LABELS}")
    endif ()
    set_tests_properties(${name} PROPERTIES
            RESOURCE_LOCK astia-qemu
            RUN_SERIAL TRUE)
    if (ASTIA_QEMU_BOOT_TIMEOUT)
        set_tests_properties(${name} PROPERTIES
                TIMEOUT "${ASTIA_QEMU_BOOT_TIMEOUT}")
    endif ()
    if (ASTIA_QEMU_BOOT_ENVIRONMENT)
        set_tests_properties(${name} PROPERTIES
                ENVIRONMENT "${ASTIA_QEMU_BOOT_ENVIRONMENT}")
    endif ()
    if (ASTIA_QEMU_BOOT_FIXTURES_REQUIRED)
        set_tests_properties(${name} PROPERTIES
                FIXTURES_REQUIRED "${ASTIA_QEMU_BOOT_FIXTURES_REQUIRED}")
    endif ()
    if (ASTIA_QEMU_BOOT_WORKING_DIRECTORY)
        set_tests_properties(${name} PROPERTIES
                WORKING_DIRECTORY "${ASTIA_QEMU_BOOT_WORKING_DIRECTORY}")
    endif ()
endfunction()

function(astia_register_script_test name label script)
    set(options EXTERNAL MANUAL)
    set(one_value_args TIMEOUT WORKING_DIRECTORY)
    set(multi_value_args ENV ARGS)
    cmake_parse_arguments(ASTIA_SCRIPT "${options}" "${one_value_args}" "${multi_value_args}" ${ARGN})

    add_test(NAME ${name}
            COMMAND ${CMAKE_COMMAND} -E env ${ASTIA_SCRIPT_ENV}
            sh ${script} ${ASTIA_SCRIPT_ARGS})
    set_tests_properties(${name} PROPERTIES
            LABELS "${label}"
            TIMEOUT "${ASTIA_SCRIPT_TIMEOUT}")
    if(";${label};" MATCHES ";qemu;")
        set_tests_properties(${name} PROPERTIES
                RESOURCE_LOCK astia-qemu)
    endif()
    if(ASTIA_SCRIPT_WORKING_DIRECTORY)
        set_tests_properties(${name} PROPERTIES
                WORKING_DIRECTORY "${ASTIA_SCRIPT_WORKING_DIRECTORY}")
    endif()
    if(ASTIA_SCRIPT_EXTERNAL AND NOT ASTIA_ENABLE_EXTERNAL_TESTS)
        set_tests_properties(${name} PROPERTIES DISABLED TRUE)
    endif()
    if(ASTIA_SCRIPT_MANUAL AND NOT ASTIA_ENABLE_MANUAL_TESTS)
        set_tests_properties(${name} PROPERTIES DISABLED TRUE)
    endif()
endfunction()
