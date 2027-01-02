if(DEFINED ASTIA_COMPILE_CMAKE_INCLUDED)
    return()
endif()
set(ASTIA_COMPILE_CMAKE_INCLUDED TRUE)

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
    # 32-bit x86 keeps x87 (libc++ headers instantiate long double); every
    # other target gets -mgeneral-regs-only when its compiler implements it.
    # The top-level probe decides (Clang's MIPS, ARMv7, RISC-V, PowerPC and
    # SPARC targets reject the option).
    if (ASTIA_COMPILER_HAS_GENERAL_REGS_ONLY AND NOT ARCH STREQUAL "i686")
        list(APPEND _astia_module_register_flags -mgeneral-regs-only)
    endif ()
    if (ARCH STREQUAL "ppc")
        # ppc32 has no 64-bit atomics; the runtime's libcall lowering is the
        # documented cost (see Compilers.cmake), not a module warning.
        list(APPEND _astia_module_register_flags -Wno-atomic-alignment)
    endif ()
    # Custom commands do not inherit add_compile_definitions: pass the
    # 32-bit userspace ABI marker explicitly, like the kernel targets get it.
    set(_astia_module_api_flags)
    if (ASTIA_TARGET_32BIT)
        set(_astia_module_api_flags -DASTIA_API_32BIT)
    endif ()
    # Same rule as the kernel target (top-level CMakeLists): on this port the
    # coroutine frame guard is armed in Debug.  A module built without it
    # allocates frames without the canary header, and the kernel halts on the
    # first resume of that coroutine.
    if (ARCH STREQUAL "mips64" AND CMAKE_BUILD_TYPE STREQUAL "Debug")
        list(APPEND _astia_module_api_flags -DASTIA_TASK_DEBUG=1)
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
    if (ARCH STREQUAL "aarch64")
        # AArch64: modules execute from the kernel-mapping window, far
    # from the kernel image, so ADRP (+/-4 GiB) cannot reach kernel data.  The
    # large model loads addresses from literal pools (R_AARCH64_ABS64); calls
    # still use CALL26/JUMP26, which the loader routes through veneers.
        list(APPEND M_COMPILE_OPTIONS -mcmodel=large)
    endif ()
    # CMAKE_CXX_FLAGS carries the port identity (--target, CPU flags): a
    # module is kernel code for the same target as the kernel.  Split it back
    # into arguments - CMake keeps it as one space-separated string.
    separate_arguments(_astia_module_target_flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")
    # Sanitizer instrumentation cannot cross the module boundary: a .km is
    # linked with ld -r and its imports are checked, so __asan_*/__ubsan_*
    # references would fail the loadable-module contract (astiakrn#1310).
    # Keep the target identity flags, drop the sanitizer ones.
    list(FILTER _astia_module_target_flags EXCLUDE REGEX "^-f(no-)?sanitize")
    list(APPEND _astia_module_target_flags -fno-sanitize=all)
    _astia_add_compile_command(
            "${M_OUTPUT}"
            COMMAND ${CMAKE_CXX_COMPILER} ${_astia_module_target_flags} ${M_COMPILE_OPTIONS}
                    ${_astia_module_register_flags} ${_astia_module_api_flags}
                    -fno-sanitize=all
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
            -I${ASTIA_KERNEL_SOURCE_DIR}/include
            -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
            -I${ASTIA_ARCH_INCLUDE_DIR}
            ${ASTIA_HOST_SANITIZER_COMPILE_OPTIONS} ${U_COMPILE_OPTIONS})
    set(_link_options
            ${ASTIA_HOST_SANITIZER_LINK_OPTIONS} ${U_LINK_OPTIONS})
    list(APPEND U_SOURCES
            ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/host_unit_runtime.cpp)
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
