file(GLOB_RECURSE ASTIA_MOD_SYSCALL_SOURCES CONFIGURE_DEPENDS syscalls/*.cpp)

find_program(ASTIA_MOD_XXD xxd REQUIRED)

set(_astia_mod_arch_flags)
if (ARCH STREQUAL "x86_64")
    set(_astia_mod_arch_flags -mno-red-zone -mcmodel=large)
elseif (ARCH STREQUAL "aarch64")
    set(_astia_mod_arch_flags -mno-outline-atomics)
elseif (ARCH STREQUAL "mips" OR ARCH STREQUAL "mips64")
    # clang is the compiler here (there is no MIPS GNU cross driver), so the
    # target triple and CPU flags must be passed explicitly to every manual
    # module compile.
    separate_arguments(_astia_mod_mips_flags NATIVE_COMMAND "${ASTIA_CPU_FLAGS}")
    set(_astia_mod_arch_flags --target=${ASTIA_TRIPLE} ${_astia_mod_mips_flags}
            -isystem ${ASTIA_PORT_CXX_HEADERS}
            -isystem ${_astia_cxx_target_headers})
endif ()

set(ASTIA_DEVFS_MODULE_BLOB ${CMAKE_CURRENT_BINARY_DIR}/devfs_resident_blob.cpp)

# The resident devfs is a module from the integration tree.  A bare kernel
# checkout has no modules/, so link an empty image instead and let the
# integration build provide the real one.
if(EXISTS "${ASTIA_KERNEL_SOURCE_DIR}/modules/devfs/devfs.cpp")
    set(ASTIA_DEVFS_MODULE_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/devfs_resident.o)

    add_custom_command(
            OUTPUT ${ASTIA_DEVFS_MODULE_OBJECT}
            COMMAND ${CMAKE_CXX_COMPILER}
                    -std=c++20 -ffreestanding -fno-builtin -fno-pic -fno-pie
                    -fno-exceptions -fno-rtti -fno-threadsafe-statics
                    -fno-stack-protector -fno-omit-frame-pointer
                    ${_astia_mod_arch_flags}
                    -fno-asynchronous-unwind-tables -fno-use-cxa-atexit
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

# MIPS has no big-endian ELF64 module loader yet: link the resident devfs
# into the kernel and mount /dev directly (ASTIA_DEVFS_BUILTIN in init.cpp).
if (ARCH STREQUAL "mips" OR ARCH STREQUAL "mips64")
    target_sources(mod PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/devfs/devfs.cpp
    )
    target_compile_definitions(mod PRIVATE ASTIA_DEVFS_BUILTIN=1)
endif ()

