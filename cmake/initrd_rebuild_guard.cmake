# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Arlirad
#
# Guard for issue #1324: touching a file that an initrd archive packages must
# rebuild that archive.  A custom target in another custom command's DEPENDS is
# only an order-only dependency, so a pre-fix rule kept booting stale binaries.

foreach(_required
        ASTIA_BUILD_DIR
        ASTIA_ARCHIVE
        ASTIA_TOUCH_INPUT
        ASTIA_BUILD_TARGETS)
    if(NOT DEFINED ${_required} OR "${${_required}}" STREQUAL "")
        message(FATAL_ERROR "Missing required variable: ${_required}")
    endif()
endforeach()

foreach(_path IN ITEMS "${ASTIA_ARCHIVE}" "${ASTIA_TOUCH_INPUT}")
    if(NOT EXISTS "${_path}")
        message(FATAL_ERROR
                "Missing ${_path}; build the archive before running this guard")
    endif()
endforeach()

execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${ASTIA_BUILD_DIR}"
            --target ${ASTIA_BUILD_TARGETS} --parallel 4
    RESULT_VARIABLE _initial_result
    OUTPUT_VARIABLE _initial_output
    ERROR_VARIABLE _initial_error)
if(NOT _initial_result EQUAL 0)
    message(FATAL_ERROR
            "Initial build failed:\n${_initial_output}\n${_initial_error}")
endif()

file(SHA256 "${ASTIA_ARCHIVE}" _archive_before)
file(TOUCH "${ASTIA_TOUCH_INPUT}")

execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${ASTIA_BUILD_DIR}"
            --target ${ASTIA_BUILD_TARGETS} --parallel 4
    RESULT_VARIABLE _rebuild_result
    OUTPUT_VARIABLE _rebuild_output
    ERROR_VARIABLE _rebuild_error)
if(NOT _rebuild_result EQUAL 0)
    message(FATAL_ERROR
            "Rebuild after touching ${ASTIA_TOUCH_INPUT} failed:\n"
            "${_rebuild_output}\n${_rebuild_error}")
endif()

file(SHA256 "${ASTIA_ARCHIVE}" _archive_after)
if(_archive_before STREQUAL _archive_after)
    message(FATAL_ERROR
            "${ASTIA_ARCHIVE} was not rebuilt after ${ASTIA_TOUCH_INPUT} changed.\n"
            "The archive must depend on the file it packages, not on a custom "
            "target: a custom target is only an order-only dependency.")
endif()
