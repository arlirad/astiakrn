# Native userspace programs used by the PID-1/daemond boot fixtures.
#
# They live in their own directory on purpose: the Unix Makefiles generator
# copies a custom command's rule into every target in the SAME directory that
# depends on its output, and each target is driven by its own recursive make -
# parallel builds then rewrote native_daemond.o while another make was linking
# it (astiakrn#426).  Consumers elsewhere keep the file in DEPENDS for
# timestamp tracking and add astia_native_programs for ordering.

# Native PID-1 split: init only bootstraps/waits for daemond; daemond owns
# the fixed-capacity, non-shell rc file.  Keep this as a separate image
# from init_user, whose purpose is the raw syscall ABI regression.
function(astia_add_native_program name source extra_include)
    set(_native_object ${_fix_dir}/${name}.o)
    set(_native_objects ${_native_object})
    set(_native_extra_objects)
    set(_native_sources ${source})
    if (extra_include)
        set(_native_extra_include -I${extra_include})
    else ()
        set(_native_extra_include)
    endif ()
    foreach (_extra_source IN LISTS ARGN)
        get_filename_component(_extra_name ${_extra_source} NAME_WE)
        set(_extra_object ${_fix_dir}/${name}-${_extra_name}.o)
        astia_add_compile_command(${_extra_object}
                COMMAND ${CMAKE_C_COMPILER} ${ASTIA_API_WIDTH_FLAGS} -c -fPIE -ffreestanding
                -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone
                -fno-builtin -I${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
                -I${ASTIA_KERNEL_SOURCE_DIR}/../utils/astiautils/include
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH} ${_native_extra_include}
                -o ${_extra_object} ${_extra_source}
                DEPENDS ${_extra_source}
                COMMENT "Building native ${name} ${_extra_name} object")
        list(APPEND _native_objects ${_extra_object})
        list(APPEND _native_extra_objects ${_extra_object})
        list(APPEND _native_sources ${_extra_source})
    endforeach ()
    astia_add_compile_command(${_native_object}
            COMMAND ${CMAKE_C_COMPILER} ${ASTIA_API_WIDTH_FLAGS} -c -fPIE -ffreestanding
            -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone
            -fno-builtin -I${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
            -I${ASTIA_KERNEL_SOURCE_DIR}/../utils/astiautils/include
            -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH} ${_native_extra_include}
            -o ${_native_object} ${source}
            DEPENDS ${source}
            COMMENT "Building native ${name} object")
    add_custom_command(
            OUTPUT ${_fix_dir}/${name}
            COMMAND ${CMAKE_C_COMPILER} -nostdlib -pie -Wl,-e,_start
            -Wl,--dynamic-linker=/lib/ld.astia.so
            -Wl,-rpath-link,${_fix_dir}
            -o ${_fix_dir}/${name} ${_fix_dir}/crt0.o ${_native_objects}
            ${_libc_shared_so} $<TARGET_FILE:astia_userspace_utils> -lgcc
            DEPENDS ${_native_object} ${_native_extra_objects}
            ${_fix_dir}/crt0.o ${_init_libc_dep}
            ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/daemond.h
            ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/reply.h
            ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/units.h
            ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include/daemon_protocol.h
            ${ASTIA_KERNEL_SOURCE_DIR}/../utils/coreutils/src/common.h
            astia_userspace_crt0 astia_userspace_libc_shared
            astia_userspace_utils
            ${_libc_shared_target}
            COMMENT "Building native ${name} image")
    add_custom_target(astia_build_${name}
            DEPENDS ${_fix_dir}/${name})
endfunction()
astia_add_native_program(native_init
        ${ASTIA_KERNEL_SOURCE_DIR}/../init/init.c "")
astia_add_native_program(native_daemond
        ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/daemond.c ""
        ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/units.c
        ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/stop.c
        ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/reply.c)
astia_add_native_program(native_daemondctl
        ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/daemonctl.c
        ${ASTIA_KERNEL_SOURCE_DIR}/../daemond)
astia_add_native_program(native_ps
        ${ASTIA_KERNEL_SOURCE_DIR}/../utils/coreutils/src/ps.c
        ${ASTIA_KERNEL_SOURCE_DIR}/../utils/coreutils/src)
astia_add_native_program(native_true
        ${ASTIA_KERNEL_SOURCE_DIR}/../utils/coreutils/src/true.c
        ${ASTIA_KERNEL_SOURCE_DIR}/../utils/coreutils/src)
astia_add_native_program(native_stop_client
        ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/stop_client.c "")
add_custom_target(astia_native_programs
        DEPENDS astia_build_native_init astia_build_native_daemond
        astia_build_native_daemondctl astia_build_native_ps
        astia_build_native_true astia_build_native_stop_client)
