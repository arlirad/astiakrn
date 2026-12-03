# Kernel targets are freestanding and link with -nostdlib.  GCC 16 reports
# linker pass-through options that CMake converts into implicit host runtime
# entries (for example -lgcc_s_asneeded), which are inappropriate here and
# cannot resolve under -static.  Host tests are configured in the sibling
# tests/ directory after this one and keep their normal implicit libraries.
set(CMAKE_C_IMPLICIT_LINK_LIBRARIES "")
set(CMAKE_CXX_IMPLICIT_LINK_LIBRARIES "")

# Core source directories
if (ARCH STREQUAL "aarch64")
    # The generic full kernel graph (paging, IRQ, devices, scheduler) has no
    # AArch64 production implementation yet.  This stage owns its complete
    # source composition so x86 keeps the existing target graph unchanged.
    add_subdirectory(lib)
    add_subdirectory(arch)
    add_subdirectory(dbg)
    add_subdirectory(plat/aarch64-virt)
    add_subdirectory(boot/aarch64-virt)
    add_subdirectory(acpi)
    return()
endif ()

add_subdirectory(lib)
add_subdirectory(net)
add_subdirectory(io)
add_subdirectory(ipc)
add_subdirectory(dbg)
add_subdirectory(core)
add_subdirectory(crypto)
add_subdirectory(mm)
add_subdirectory(fs)
add_subdirectory(proc)
add_subdirectory(dl)
add_subdirectory(sys)
add_subdirectory(util)
add_subdirectory(hw)
add_subdirectory(dev)
add_subdirectory(log)
add_subdirectory(elf)
add_subdirectory(initrd)
add_subdirectory(mod)
add_subdirectory(init)
add_subdirectory(boot)
add_subdirectory(acpi)
add_subdirectory(arch)
add_subdirectory(plat)

set(_astia_kernel_libs
        -Wl,--whole-archive
        init
        net
        io
        fs
        core
        crypto
        proc
        dl
        sys
        arch_${ARCH}
        mm
        hw
        dev
        log
        elf
        initrd
        mod
        boot_${BOOT}
        acpi_madt
        acpi
        plat_${PLATFORM}
        util
        libcore
        libcore_freestanding
        dbg
        -Wl,--no-whole-archive
)

# Every kernel executable carries .kernel_symbols.  Link it once with a tiny
# placeholder, measure the exported symbols from that image, then relink with
# the measured reservation.  The wrapper only passes the byte count between
# links; the post-link generator fills the table from the final image.
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(CMAKE_CXX_LINK_EXECUTABLE
            "${Python3_EXECUTABLE} ${ASTIA_KERNEL_SOURCE_DIR}/scripts/link_kernel_symbols.py <CMAKE_CXX_COMPILER> ${ASTIA_KERNEL_SOURCE_DIR}/scripts/generate_module_symbols.py <FLAGS> <CMAKE_CXX_LINK_FLAGS> <LINK_FLAGS> <OBJECTS> -o <TARGET> <LINK_LIBRARIES>")
endif ()

function(astia_configure_kernel target)
    target_include_directories(${target} PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/test
    )
    target_link_libraries(${target} PRIVATE ${_astia_kernel_libs})
    target_link_options(${target} PRIVATE
            -T ${ASTIA_LINKER_SCRIPT}
    )
endfunction()

# Production kernel entrypoint: initialization only. Hardware assertions
# live in astiakrn_test, which is what the QEMU CTests boot.
add_executable(astiakrn kmain.cpp)
astia_configure_kernel(astiakrn)

function(astia_generate_module_symbols target)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS
            ${ASTIA_LINKER_SCRIPT}
            ${ASTIA_KERNEL_SOURCE_DIR}/scripts/generate_module_symbols.py)
    add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${Python3_EXECUTABLE}
                    ${ASTIA_KERNEL_SOURCE_DIR}/scripts/generate_module_symbols.py
                    $<TARGET_FILE:${target}>
            VERBATIM)
endfunction()
astia_generate_module_symbols(astiakrn)

if (ARCH STREQUAL "x86_64")
    set(ASTIA_SELFTEST_ARCH_SOURCE test/selftest_x86_64.cpp)
else ()
    message(FATAL_ERROR "No production self-test policy for ARCH=${ARCH}")
endif ()

add_executable(astiakrn_test
        test_kmain.cpp
        test/selftest.cpp
        ${ASTIA_SELFTEST_ARCH_SOURCE}
)
astia_configure_kernel(astiakrn_test)
target_compile_definitions(astiakrn_test PRIVATE ASTIA_RUN_SELFTEST=1)
astia_generate_module_symbols(astiakrn_test)

add_executable(astiakrn_runtime
        test_kmain.cpp
)
astia_configure_kernel(astiakrn_runtime)
astia_generate_module_symbols(astiakrn_runtime)
target_compile_definitions(astiakrn_runtime PRIVATE ASTIA_RUN_SELFTEST=0)
option(ASTIA_RUNTIME_SKIP_LIFECYCLE "Skip userspace lifecycle for module-only runtime fixtures" OFF)
if (ASTIA_RUNTIME_SKIP_LIFECYCLE)
    target_compile_definitions(astiakrn_runtime PRIVATE ASTIA_RUN_LIFECYCLE=0)
endif ()

add_executable(astiakrn_module_runtime
        test_kmain.cpp
)
astia_configure_kernel(astiakrn_module_runtime)
astia_generate_module_symbols(astiakrn_module_runtime)
target_compile_definitions(astiakrn_module_runtime PRIVATE
        ASTIA_RUN_SELFTEST=0 ASTIA_RUN_LIFECYCLE=0)

add_executable(astiakrn_acpi ${ASTIA_KERNEL_SOURCE_DIR}/tests/acpi_kmain.cpp)
astia_configure_kernel(astiakrn_acpi)
astia_generate_module_symbols(astiakrn_acpi)

add_executable(astiakrn_acpi_reject
        ${ASTIA_KERNEL_SOURCE_DIR}/tests/acpi_kmain.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/tests/acpi_test_fixtures.cpp)
astia_configure_kernel(astiakrn_acpi_reject)
astia_generate_module_symbols(astiakrn_acpi_reject)
