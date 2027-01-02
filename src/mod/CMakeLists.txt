file(GLOB_RECURSE ASTIA_MOD_SYSCALL_SOURCES CONFIGURE_DEPENDS syscalls/*.cpp)

find_program(ASTIA_MOD_XXD xxd REQUIRED)

set(_astia_mod_arch_flags)
if (ARCH STREQUAL "x86_64")
    set(_astia_mod_arch_flags -mno-red-zone -mcmodel=large)
elseif (ARCH STREQUAL "aarch64")
    # The resident module is loaded like any other: modules execute from the kernel-mapping window, far
    # from the kernel image, so ADRP (+/-4 GiB) cannot reach kernel data.  The
    # large model loads addresses from literal pools (R_AARCH64_ABS64); calls
    # still use CALL26/JUMP26, which the loader routes through veneers.
    set(_astia_mod_arch_flags -mno-outline-atomics -mcmodel=large)
elseif (ARCH STREQUAL "sparc")
    # The module command invokes the compiler directly, so the target
    # identity comes from the port flags rather than CMake's compile rule.
    set(_astia_mod_arch_flags --target=sparc-unknown-elf -mcpu=v8 -mbig-endian
            -DASTIA_PAGE_SIZE_OVERRIDE=4096)
    # Clang finds no target C++ standard library for sparc-unknown-elf; the
    # toolchain borrows the host's freestanding headers.
    foreach (_astia_mod_std_include IN LISTS ASTIA_CXX_STD_INCLUDE)
        list(APPEND _astia_mod_arch_flags -isystem ${_astia_mod_std_include})
    endforeach ()
elseif (ARCH STREQUAL "mips" OR ARCH STREQUAL "mips64")
    # clang is the compiler here (there is no MIPS GNU cross driver), so the
    # target triple and CPU flags must be passed explicitly to every manual
    # module compile.
    separate_arguments(_astia_mod_mips_flags NATIVE_COMMAND "${ASTIA_CPU_FLAGS}")
    set(_astia_mod_arch_flags --target=${ASTIA_TRIPLE} ${_astia_mod_mips_flags}
            -isystem ${ASTIA_PORT_CXX_HEADERS}
            -isystem ${_astia_cxx_target_headers})
elseif (ARCH STREQUAL "ppc64")
    # The resident module is compiled by a custom command, so it does not
    # inherit the kernel toolchain flags: repeat the ppc64 target identity.
    separate_arguments(_astia_mod_cpu_flags NATIVE_COMMAND "${ASTIA_CPU_FLAGS}")
    # The kernel runs with VSX/Altivec unavailable and does not save that
    # state across context switches, so resident modules are integer-only.
    set(_astia_mod_arch_flags
            --target=${ASTIA_TRIPLE} ${_astia_mod_cpu_flags} -mno-vsx -mno-altivec
            -nostdinc++ -isystem /usr/include/c++/16
            -isystem /usr/include/c++/16/x86_64-pc-linux-gnu)
elseif (ARCH STREQUAL "ppc")
    # The module compile below invokes the compiler driver directly (no CMake
    # target plumbing), so the ppc target identity must be spelled out.
    separate_arguments(_astia_mod_cpu_flags NATIVE_COMMAND "${ASTIA_CPU_FLAGS}")
    set(_astia_mod_arch_flags --target=${ASTIA_TRIPLE} ${_astia_mod_cpu_flags}
            -m${ASTIA_ENDIAN}-endian)
elseif (CMAKE_CXX_COMPILER MATCHES "clang")
    # clang selects the target per invocation; the module custom command below
    # bypasses CMake's compiler launcher, so pass the triple explicitly.
    set(_astia_mod_arch_flags --target=${ASTIA_TRIPLE})
endif ()

# A port may need extra driver flags (for example the target CPU flags) that
# are normally carried by CMAKE_CXX_FLAGS.
if (ASTIA_PORT_MODULE_FLAGS)
    separate_arguments(_astia_port_module_flags NATIVE_COMMAND
            "${ASTIA_PORT_MODULE_FLAGS}")
    set(_astia_mod_arch_flags ${_astia_mod_arch_flags} ${_astia_port_module_flags})
endif ()

# Custom commands do not inherit add_compile_definitions: pass the 32-bit
# ABI marker explicitly, like the kernel targets get it.
set(_astia_mod_api_flags)
if (ASTIA_TARGET_32BIT)
    set(_astia_mod_api_flags -DASTIA_API_32BIT)
endif ()

set(ASTIA_DEVFS_MODULE_BLOB ${CMAKE_CURRENT_BINARY_DIR}/devfs_resident_blob.cpp)

separate_arguments(_astia_mod_cxx_flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")

# The resident devfs is a module from the integration tree.  A bare kernel
# checkout has no modules/, so link an empty image instead and let the
# integration build provide the real one.
if(EXISTS "${ASTIA_KERNEL_SOURCE_DIR}/modules/devfs/devfs.cpp")
    set(ASTIA_DEVFS_MODULE_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/devfs_resident.o)

    # A custom command passes each variable as one argument: split the flag
    # string so the compiler sees the individual options.
    separate_arguments(_astia_mod_cxx_flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")

    add_custom_command(
            OUTPUT ${ASTIA_DEVFS_MODULE_OBJECT}
            COMMAND ${CMAKE_CXX_COMPILER}
                    -std=c++20
                    ${_astia_mod_cxx_flags}
                    ${_astia_mod_arch_flags} ${_astia_mod_api_flags}
                    -Wall -Wextra -Werror -pedantic
                    -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                    -MMD -MF ${ASTIA_DEVFS_MODULE_OBJECT}.d
                    -c ${ASTIA_KERNEL_SOURCE_DIR}/modules/devfs/devfs.cpp
                    -o ${ASTIA_DEVFS_MODULE_OBJECT}
            DEPFILE ${ASTIA_DEVFS_MODULE_OBJECT}.d
            DEPENDS
                    ${ASTIA_KERNEL_SOURCE_DIR}/modules/devfs/devfs.cpp
                    ${ASTIA_KERNEL_SOURCE_DIR}/modules/devfs/devfs.hpp
            COMMENT "Compiling resident devfs boot module"
            VERBATIM)

    add_custom_command(
            OUTPUT ${ASTIA_DEVFS_MODULE_BLOB}
            COMMAND ${CMAKE_COMMAND} -E env XXD=${ASTIA_MOD_XXD}
                    sh ${ASTIA_KERNEL_SOURCE_DIR}/tests/embed_blob.sh
                    ${ASTIA_DEVFS_MODULE_OBJECT} astia_devfs_module_image
                    ${ASTIA_DEVFS_MODULE_BLOB}
            DEPENDS ${ASTIA_DEVFS_MODULE_OBJECT}
                    ${ASTIA_KERNEL_SOURCE_DIR}/tests/embed_blob.sh
            COMMENT "Embedding resident devfs boot module"
            VERBATIM)
else()
    file(WRITE ${ASTIA_DEVFS_MODULE_BLOB}
            "unsigned char astia_devfs_module_image[] = {0};\n"
            "unsigned int astia_devfs_module_image_len = 0;\n")
endif()

add_library(mod STATIC
        ${ASTIA_MOD_SYSCALL_SOURCES}
        ${ASTIA_DEVFS_MODULE_BLOB}
        exports.cpp
        module.cpp
        module_image.cpp
        module_symbols.cpp
        irq_route.cpp
        init.cpp
)

target_include_directories(mod PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/log
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys
)

target_link_libraries(mod PUBLIC elf initrd libcore mm dev net log proc fs io sys)

# The 32-bit MIPS port still has no big-endian ELF32 module loader: link the
# resident devfs into the kernel and mount /dev directly
# (ASTIA_DEVFS_BUILTIN in init.cpp).  MIPS64 used the same fallback until its
# ELF64 ET_REL loader gained the MIPS relocation forms - it now loads devfs as
# a module ("devfs resident rc=0").
if (ARCH STREQUAL "mips" AND
        EXISTS ${ASTIA_KERNEL_SOURCE_DIR}/modules/devfs/devfs.cpp)
    target_sources(mod PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/devfs/devfs.cpp
    )
    target_compile_definitions(mod PRIVATE ASTIA_DEVFS_BUILTIN=1)
endif ()
