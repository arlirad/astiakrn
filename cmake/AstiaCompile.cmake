function(_astia_add_compile_command output)
    cmake_parse_arguments(A "" "DEPFILE;COMMENT" "COMMAND;DEPENDS" ${ARGN})
    if(NOT A_DEPFILE)
        set(A_DEPFILE "${output}.d")
    endif()
    add_custom_command(
            OUTPUT "${output}"
            COMMAND ${A_COMMAND}
                    -MMD -MF "${A_DEPFILE}" -MT "${output}"
            DEPFILE "${A_DEPFILE}"
            DEPENDS ${A_DEPENDS}
            COMMENT "${A_COMMENT}"
            VERBATIM)
endfunction()

function(astia_add_module_object)
    cmake_parse_arguments(M "" "OUTPUT;SOURCE;COMMENT" "COMPILE_OPTIONS;DEPENDS"
            ${ARGN})
    if(NOT M_OUTPUT OR NOT M_SOURCE)
        message(FATAL_ERROR "astia_add_module_object requires OUTPUT and SOURCE")
    endif()
    # Modules run in the kernel and never save FPU state; keep the compiler
    # off SSE the same way the kernel is built.  Without this clang emits
    # movss/movaps for plain copies, and an SSE store to a device BAR is not
    # emulated by KVM (KVM internal error, suberror 1).
    _astia_add_compile_command(
            "${M_OUTPUT}"
            COMMAND ${CMAKE_CXX_COMPILER} -mgeneral-regs-only ${M_COMPILE_OPTIONS}
                    -c "${M_SOURCE}" -o "${M_OUTPUT}"
            DEPENDS "${M_SOURCE}" ${M_DEPENDS}
            COMMENT "${M_COMMENT}")
endfunction()

function(astia_add_host_unit)
    cmake_parse_arguments(U "" "OUTPUT;COMMENT"
            "COMPILE_OPTIONS;SOURCES;LINK_OPTIONS;DEPENDS" ${ARGN})
    if(NOT U_OUTPUT OR NOT U_SOURCES)
        message(FATAL_ERROR "astia_add_host_unit requires OUTPUT and SOURCES")
    endif()
    set(_compile_options
            ${ASTIA_HOST_SANITIZER_COMPILE_OPTIONS} ${U_COMPILE_OPTIONS})
    set(_link_options
            ${ASTIA_HOST_SANITIZER_LINK_OPTIONS} ${U_LINK_OPTIONS})
    set(_objects)
    set(_index 0)
    foreach(_source IN LISTS U_SOURCES)
        set(_object "${U_OUTPUT}.${_index}.o")
        _astia_add_compile_command(
                "${_object}"
                COMMAND ${CMAKE_CXX_COMPILER} ${_compile_options}
                        -c "${_source}" -o "${_object}"
                DEPENDS "${_source}" ${U_DEPENDS}
                COMMENT "Compiling ${_source}")
        list(APPEND _objects "${_object}")
        math(EXPR _index "${_index} + 1")
    endforeach()
    add_custom_command(
            OUTPUT "${U_OUTPUT}"
            COMMAND ${CMAKE_CXX_COMPILER} ${_objects} ${_link_options}
                    -o "${U_OUTPUT}"
            DEPENDS ${_objects} ${U_DEPENDS}
            COMMENT "${U_COMMENT}"
            VERBATIM)
endfunction()
