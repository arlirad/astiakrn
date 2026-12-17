# Ring-3 userspace fixture images shared by the boot test targets.
#
# These custom commands live in their own directory on purpose: the Unix
# Makefiles generator copies a custom command's rule into every target in the
# SAME directory that depends on its output, and each target is driven by its
# own recursive make - parallel builds then link init_libc concurrently
# (astiakrn#397).  Consumers in the parent directory keep the file in DEPENDS
# (timestamp tracking) and add the producing target for ordering.

astia_add_compile_command(${_fix_dir}/crt0.o
        COMMAND ${CMAKE_C_COMPILER} -c -ffreestanding -fPIE -fno-builtin
        -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone
        -o ${_fix_dir}/crt0.o ${ASTIA_KERNEL_SOURCE_DIR}/tests/crt0.S
        DEPENDS ${ASTIA_KERNEL_SOURCE_DIR}/tests/crt0.S
        COMMENT "Compiling userspace CRT0 fixture")
add_custom_target(astia_userspace_crt0
        DEPENDS ${_fix_dir}/crt0.o)

if (ASTIA_CROSS_USERSPACE AND ASTIA_CLANG)
    set(_cross_dir ${_fix_dir}/clang)
    set(_cross_libc_sources ${_astia_libc_abs_sources})
    file(GLOB _cross_abi_headers CONFIGURE_DEPENDS
            ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/api/*.h)
    file(GLOB_RECURSE _cross_libc_headers CONFIGURE_DEPENDS
            ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include/*.h
            ${ASTIA_KERNEL_SOURCE_DIR}/../libc/src/*.h
            ${ASTIA_KERNEL_SOURCE_DIR}/../libc/src/*.inc)
    add_custom_command(
            OUTPUT ${_cross_dir}/image/init_libc
            BYPRODUCTS ${_cross_dir}/image/libc.so
            COMMAND ${CMAKE_COMMAND} -E env
            ASTIA_CROSS_BUILD=${_cross_dir}
            ASTIA_SYSROOT=${_cross_dir}/sysroot
            CLANG=${ASTIA_CLANG}
            ${ASTIA_KERNEL_SOURCE_DIR}/../toolchain/build-init-libc.sh
            DEPENDS
            ${ASTIA_KERNEL_SOURCE_DIR}/../toolchain/build-init-libc.sh
            ${ASTIA_KERNEL_SOURCE_DIR}/../toolchain/astia-x86_64-clang.cmake
            ${ASTIA_KERNEL_SOURCE_DIR}/tests/crt0.S
            ${ASTIA_KERNEL_SOURCE_DIR}/tests/init_libc.c
            ${_cross_libc_sources}
            ${ASTIA_KERNEL_SOURCE_DIR}/../libc/CMakeLists.txt
            ${_cross_abi_headers}
            ${_cross_libc_headers}
            COMMENT "Cross-building libc-backed userspace image init_libc"
    )
    add_custom_target(astia_cross_libc_fixture
            DEPENDS ${_cross_dir}/image/init_libc)
else ()
    astia_add_compile_command(${_fix_dir}/init_libc_main.o
            COMMAND ${CMAKE_C_COMPILER} -c -fPIE -ffreestanding
            -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone
            -fno-builtin -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
            -I${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
            -o ${_fix_dir}/init_libc_main.o
            ${ASTIA_KERNEL_SOURCE_DIR}/tests/init_libc.c
            DEPENDS ${ASTIA_KERNEL_SOURCE_DIR}/tests/init_libc.c
            COMMENT "Compiling libc-backed userspace image init_libc")
    add_custom_command(
            OUTPUT ${_fix_dir}/init_libc
            COMMAND ${CMAKE_C_COMPILER} -nostdlib -pie -Wl,-e,_start
            -Wl,--dynamic-linker=/lib/ld.astia.so
            -Wl,-rpath-link,${_fix_dir} -lgcc
            -o ${_fix_dir}/init_libc ${_fix_dir}/crt0.o
            ${_fix_dir}/init_libc_main.o ${_libc_shared_so}
            DEPENDS ${_fix_dir}/crt0.o ${_fix_dir}/init_libc_main.o
            ${ASTIA_KERNEL_SOURCE_DIR}/tests/crt0.S
            ${ASTIA_KERNEL_SOURCE_DIR}/tests/init_libc.c
            astia_userspace_libc_shared
            COMMENT "Linking libc-backed userspace image init_libc"
    )
    add_custom_target(astia_init_libc
            DEPENDS ${_fix_dir}/init_libc)
endif ()
