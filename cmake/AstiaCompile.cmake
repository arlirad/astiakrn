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

function(astia_add_compile_command output)
    _astia_add_compile_command("${output}" ${ARGN})
endfunction()

function(astia_add_module_object)
    cmake_parse_arguments(M "" "OUTPUT;SOURCE;COMMENT" "COMPILE_OPTIONS;DEPENDS"
            ${ARGN})
    if(NOT M_OUTPUT OR NOT M_SOURCE)
        message(FATAL_ERROR "astia_add_module_object requires OUTPUT and SOURCE")
    endif()
    # Loadable modules are kernel code and follow the kernel's no-XMM rule:
    # nothing saves XMM state across a thread switch, and a compiler-chosen
    # `movaps` spill assumes a 16-byte-aligned stack that not every kernel
    # entry path provides.  Apply the flags here so a module cannot forget
    # them; the per-module lists that already carry them stay harmless.
    # -mno-sse/-mno-mmx are x86-only flags; other arches keep only the
    # general-registers rule below.
    set(_astia_module_register_flags)
    if (ARCH STREQUAL "x86_64" OR ARCH STREQUAL "i686")
        set(_astia_module_register_flags -mno-sse -mno-mmx)
    endif ()
    # 32-bit x86 keeps x87 (libc++ headers instantiate long double), the
    # MIPS clang targets reject -mgeneral-regs-only entirely, ARMv7 has no
    # such option either, and neither does SPARC.
    if (NOT ARCH STREQUAL "i686" AND NOT ARCH STREQUAL "mips" AND
        NOT ARCH STREQUAL "mips64" AND NOT ARCH STREQUAL "armv7" AND
        NOT ARCH STREQUAL "sparc64")
        list(APPEND _astia_module_register_flags -mgeneral-regs-only)
    endif ()
    # Custom commands do not inherit add_compile_definitions: pass the
    # 32-bit userspace ABI marker explicitly, like the kernel targets get it.
    set(_astia_module_api_flags)
    if (ASTIA_TARGET_32BIT)
        set(_astia_module_api_flags -DASTIA_API_32BIT)
    endif ()
    # The per-module option lists carry x86_64-only tuning flags
    # (-mcmodel=large, -mno-red-zone) and register restrictions
    # (-mno-sse, -mno-mmx, -mgeneral-regs-only) that 32-bit x86 and the
    # other targets reject.
    if (NOT ARCH STREQUAL "x86_64")
        list(FILTER M_COMPILE_OPTIONS EXCLUDE REGEX "^-m(cmodel|no-red-zone)")
    endif ()
    if (NOT ARCH STREQUAL "x86_64" AND NOT ARCH STREQUAL "i686")
        list(FILTER M_COMPILE_OPTIONS EXCLUDE REGEX "^-m(no-sse|no-mmx|general-regs-only)$")
    endif ()
    # CMAKE_CXX_FLAGS carries the port identity (--target, CPU flags): a
    # module is kernel code for the same target as the kernel.  Split it back
    # into arguments - CMake keeps it as one space-separated string.
    separate_arguments(_astia_module_target_flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")
    # A caller may configure the kernel without the port's CMAKE_*_FLAGS_INIT
    # (or drive the module rule from another project), so re-assert the cached
    # port identity here: the triple, the machine flags and any port-specific
    # module flags.  Duplicates of flags already in CMAKE_CXX_FLAGS are
    # harmless - compilers keep the last value.
    if (ASTIA_TRIPLE)
        list(APPEND _astia_module_target_flags --target=${ASTIA_TRIPLE})
    endif ()
    if (ASTIA_CPU_FLAGS)
        separate_arguments(_astia_module_cpu_flags NATIVE_COMMAND "${ASTIA_CPU_FLAGS}")
        list(APPEND _astia_module_target_flags ${_astia_module_cpu_flags})
    endif ()
    if (ASTIA_PORT_MODULE_FLAGS)
        separate_arguments(_astia_module_port_flags NATIVE_COMMAND
                "${ASTIA_PORT_MODULE_FLAGS}")
        list(APPEND _astia_module_target_flags ${_astia_module_port_flags})
    endif ()
    _astia_add_compile_command(
            "${M_OUTPUT}"
            COMMAND ${CMAKE_CXX_COMPILER} ${_astia_module_target_flags} ${M_COMPILE_OPTIONS}
                    ${_astia_module_register_flags} ${_astia_module_api_flags}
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
    # Host units compile kernel sources, so they see the same port-selected
    # header overlay as the kernel build (astia/api headers include it).
    set(_compile_options
            -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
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
