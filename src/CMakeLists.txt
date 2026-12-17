# Kernel targets are freestanding and link with -nostdlib.  GCC 16 reports
# linker pass-through options that CMake converts into implicit host runtime
# entries (for example -lgcc_s_asneeded), which are inappropriate here and
# cannot resolve under -static.  Host tests are configured in the sibling
# tests/ directory after this one and keep their normal implicit libraries.
set(CMAKE_C_IMPLICIT_LINK_LIBRARIES "")
set(CMAKE_CXX_IMPLICIT_LINK_LIBRARIES "")

function(astia_configure_kernel target)
    target_include_directories(${target} PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/test
    )
    target_link_libraries(${target} PRIVATE ${_astia_kernel_libs})
    target_link_options(${target} PRIVATE
            -T ${ASTIA_LINKER_SCRIPT}
            -L ${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker
    )
endfunction()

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

# Core source directories
if (ARCH STREQUAL "sparc64")
    # SPARC64 bring-up image: early console, trap table, MMU and timer proof.
    # The generic kernel graph is not built for this port yet.
    add_subdirectory(lib)
    add_subdirectory(arch)
    add_subdirectory(dbg)
    add_subdirectory(plat/sparc64-sun4u)
    add_subdirectory(boot/sparc64-sun4u)
    return()
endif ()

if (ARCH STREQUAL "ppc64")
    add_subdirectory(lib)
    add_subdirectory(hw/serial)
    add_subdirectory(arch)
    add_subdirectory(dbg)
    add_subdirectory(plat/pseries)
    add_subdirectory(boot/pseries)

    option(ASTIA_PPC64_GENERIC
            "Build the generic kernel graph for ppc64 (link work in progress)" OFF)
    if (NOT ASTIA_PPC64_GENERIC)
        return()
    endif ()

    # Generic kernel graph.  The sources compile for ppc64; the remaining
    # arch-contract gaps are filled incrementally behind the ppc64 port.
    add_subdirectory(net)
    add_subdirectory(io)
    add_subdirectory(ipc)
    add_subdirectory(core)
    add_subdirectory(crypto)
    add_subdirectory(mm)
    add_subdirectory(fs)
    add_subdirectory(proc)
    add_subdirectory(exec)
    add_subdirectory(dl)
    add_subdirectory(sys)
    add_subdirectory(util)
    add_subdirectory(hw)
    add_subdirectory(gfx)
    add_subdirectory(dev)
    add_subdirectory(input)
    add_subdirectory(log)
    add_subdirectory(initrd)
    add_subdirectory(mod)
    add_subdirectory(init)
    add_subdirectory(acpi)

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
            gfx
            dev
            input
            log
            elf
            initrd
            mod
            boot_pseries
            acpi
            plat_pseries
            util
            libcore
            libcore_freestanding
            dbg
            -Wl,--no-whole-archive
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

    return()
endif ()

if (ARCH STREQUAL "armv7")
    option(ASTIA_ARMV7_GENERIC
            "Build the generic kernel graph for ARMv7 (link work in progress)" OFF)

    add_subdirectory(lib)
    add_subdirectory(arch)
    add_subdirectory(dbg)
    add_subdirectory(plat/armv7-virt)
    add_subdirectory(boot/armv7-virt)

    if (NOT ASTIA_ARMV7_GENERIC)
        return()
    endif ()

    # Generic kernel graph.  The sources compile for ARMv7; the remaining
    # arch-contract link gaps are the next step.
    add_subdirectory(net)
    add_subdirectory(io)
    add_subdirectory(ipc)
    add_subdirectory(core)
    add_subdirectory(crypto)
    add_subdirectory(mm)
    add_subdirectory(fs)
    add_subdirectory(proc)
    add_subdirectory(exec)
    add_subdirectory(dl)
    add_subdirectory(sys)
    add_subdirectory(util)
    add_subdirectory(hw)
    add_subdirectory(gfx)
    add_subdirectory(dev)
    add_subdirectory(input)
    add_subdirectory(log)
    add_subdirectory(initrd)
    add_subdirectory(mod)
    add_subdirectory(init)
    add_subdirectory(acpi)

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
            gfx
            dev
            input
            log
            elf
            initrd
            mod
            boot_armv7_virt
            boot_armv7_init
            acpi
            plat_armv7_virt
            util
            libcore
            libcore_freestanding
            dbg
            gcc
            -Wl,--no-whole-archive
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

    return()
endif ()

if (ARCH STREQUAL "i686")
    option(ASTIA_I686_GENERIC
            "Build the generic kernel graph for i686 (link work in progress)" OFF)

    add_subdirectory(arch)
    add_subdirectory(plat/i686-pc)
    add_subdirectory(boot/i686-pc)

    if (NOT ASTIA_I686_GENERIC)
        return()
    endif ()

    # Generic kernel graph for i686.  The arch contract (page map, context,
    # interrupt routing, TSS/user path) lives in src/arch/i686; this list
    # mirrors the x86_64 composition.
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
    add_subdirectory(exec)
    add_subdirectory(dl)
    add_subdirectory(sys)
    add_subdirectory(util)
    add_subdirectory(hw)
    add_subdirectory(gfx)
    add_subdirectory(dev)
    add_subdirectory(input)
    add_subdirectory(log)
    add_subdirectory(initrd)
    add_subdirectory(mod)
    add_subdirectory(init)
    add_subdirectory(acpi)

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
            gfx
            dev
            input
            log
            elf
            initrd
            mod
            boot_i686_pc
            acpi_madt
            acpi
            plat_i686_pc
            util
            libcore
            libcore_freestanding
            dbg
            -Wl,--no-whole-archive
            # 32-bit x86 compiler runtime for 64-bit division; 8-byte atomics
            # are provided by arch/i686/support.cpp (no libatomic).
            gcc
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

    return()
endif ()

if (ARCH STREQUAL "mips")
    option(ASTIA_MIPS_GENERIC
            "Build the generic kernel graph for MIPS (link work in progress)" OFF)

    add_subdirectory(arch)
    add_subdirectory(plat/mips-malta)
    add_subdirectory(boot/mips-malta)

    if (NOT ASTIA_MIPS_GENERIC)
        return()
    endif ()

    # Generic kernel graph for MIPS32 Malta.  The port keeps the KSEG0
    # identity map and O32 context; the remaining arch-contract gaps are
    # filled by src/arch/mips.
    add_subdirectory(lib)
    add_subdirectory(hw/serial)
    add_subdirectory(dbg)
    add_subdirectory(net)
    add_subdirectory(io)
    add_subdirectory(ipc)
    add_subdirectory(core)
    add_subdirectory(crypto)
    add_subdirectory(mm)
    add_subdirectory(fs)
    add_subdirectory(proc)
    add_subdirectory(exec)
    add_subdirectory(dl)
    add_subdirectory(sys)
    add_subdirectory(util)
    add_subdirectory(hw)
    add_subdirectory(gfx)
    add_subdirectory(dev)
    add_subdirectory(input)
    add_subdirectory(log)
    add_subdirectory(initrd)
    add_subdirectory(mod)
    add_subdirectory(init)
    add_subdirectory(acpi)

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
            gfx
            dev
            input
            log
            elf
            initrd
            mod
            boot_mips_malta
            acpi
            plat_mips_malta
            util
            libcore
            libcore_freestanding
            dbg
            -Wl,--no-whole-archive
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

    return()
endif ()

if (ARCH STREQUAL "mips64")
    add_subdirectory(lib)
    add_subdirectory(arch)
    add_subdirectory(plat/malta)
    add_subdirectory(boot/malta)
    return()
endif ()

if (ARCH STREQUAL "ppc")
    option(ASTIA_PPC_GENERIC
            "Build the generic kernel graph for 32-bit PowerPC (link work in progress)"
            OFF)

    add_subdirectory(lib)
    add_subdirectory(arch)
    add_subdirectory(dbg)
    add_subdirectory(plat/ppc-e500)
    add_subdirectory(boot/ppc-virt)

    if (NOT ASTIA_PPC_GENERIC)
        return()
    endif ()

    # Generic kernel graph.  The sources compile for 32-bit big-endian
    # PowerPC; the arch-contract surface (page_map over TLB1, decrementer
    # timer, 16550 console, ppc context switch) lives in src/arch/ppc and
    # src/boot/ppc-virt.
    add_subdirectory(net)
    add_subdirectory(io)
    add_subdirectory(ipc)
    add_subdirectory(core)
    add_subdirectory(crypto)
    add_subdirectory(mm)
    add_subdirectory(fs)
    add_subdirectory(proc)
    add_subdirectory(exec)
    add_subdirectory(dl)
    add_subdirectory(sys)
    add_subdirectory(util)
    add_subdirectory(hw)
    add_subdirectory(gfx)
    add_subdirectory(dev)
    add_subdirectory(input)
    add_subdirectory(log)
    add_subdirectory(initrd)
    add_subdirectory(mod)
    add_subdirectory(init)
    add_subdirectory(acpi)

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
            gfx
            dev
            input
            log
            elf
            initrd
            mod
            boot_ppc_virt
            acpi
            plat_ppc_e500
            util
            libcore
            libcore_freestanding
            dbg
            -Wl,--no-whole-archive
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

    return()
endif ()

if (ARCH STREQUAL "riscv64")
    add_subdirectory(lib)
    add_subdirectory(hw/serial)
    add_subdirectory(arch)
    add_subdirectory(dbg)
    add_subdirectory(plat/riscv64-virt)
    add_subdirectory(boot/riscv64-virt)

    option(ASTIA_RISCV64_GENERIC
            "Build the generic kernel graph for RISC-V 64-bit (link work in progress)" OFF)
    if (NOT ASTIA_RISCV64_GENERIC)
        return()
    endif ()

    # Generic kernel graph.  The riscv64 port keeps the Sv39 kernel map and
    # the S-mode trap frame; the remaining arch-contract gaps are filled by
    # src/arch/riscv64.
    add_subdirectory(net)
    add_subdirectory(io)
    add_subdirectory(ipc)
    add_subdirectory(core)
    add_subdirectory(crypto)
    add_subdirectory(mm)
    add_subdirectory(fs)
    add_subdirectory(proc)
    add_subdirectory(exec)
    add_subdirectory(dl)
    add_subdirectory(sys)
    add_subdirectory(util)
    add_subdirectory(hw)
    add_subdirectory(gfx)
    add_subdirectory(dev)
    add_subdirectory(input)
    add_subdirectory(log)
    add_subdirectory(initrd)
    add_subdirectory(mod)
    add_subdirectory(init)
    add_subdirectory(acpi)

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
            gfx
            dev
            input
            log
            elf
            initrd
            mod
            boot_riscv64_virt
            plat_riscv64_virt
            util
            libcore
            libcore_freestanding
            dbg
            -Wl,--no-whole-archive
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

    return()
endif ()

if (ARCH STREQUAL "riscv32")
    add_subdirectory(lib)
    add_subdirectory(arch)
    add_subdirectory(plat/riscv32-virt)
    add_subdirectory(boot/riscv32-virt)

    option(ASTIA_RISCV32_GENERIC
            "Build the generic kernel graph for RISC-V 32-bit (link work in progress)" OFF)
    if (NOT ASTIA_RISCV32_GENERIC)
        return()
    endif ()

    # Generic kernel graph.  The riscv32 port keeps the Sv32 kernel map and
    # the S-mode trap frame; the remaining arch-contract gaps are filled by
    # src/arch/riscv32.
    add_subdirectory(dbg)
    add_subdirectory(net)
    add_subdirectory(io)
    add_subdirectory(ipc)
    add_subdirectory(core)
    add_subdirectory(crypto)
    add_subdirectory(mm)
    add_subdirectory(fs)
    add_subdirectory(proc)
    add_subdirectory(exec)
    add_subdirectory(dl)
    add_subdirectory(sys)
    add_subdirectory(util)
    add_subdirectory(hw)
    add_subdirectory(gfx)
    add_subdirectory(dev)
    add_subdirectory(input)
    add_subdirectory(log)
    add_subdirectory(initrd)
    add_subdirectory(mod)
    add_subdirectory(init)
    add_subdirectory(acpi)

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
            gfx
            dev
            input
            log
            elf
            initrd
            mod
            boot_riscv32_virt
            plat_riscv32_virt
            util
            libcore
            libcore_freestanding
            dbg
            -Wl,--no-whole-archive
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

    return()
endif ()

if (ARCH STREQUAL "sparc")
    add_subdirectory(lib)
    add_subdirectory(arch)
    add_subdirectory(plat/sparc-sun4m)
    add_subdirectory(boot/sparc-sun4m)
    return()
endif ()

if (ARCH STREQUAL "aarch64")
    add_subdirectory(lib)
    add_subdirectory(hw/serial)
    add_subdirectory(arch)
    add_subdirectory(dbg)
    add_subdirectory(plat/aarch64-virt)
    add_subdirectory(boot/aarch64-virt)

    option(ASTIA_AARCH64_GENERIC
            "Build the generic kernel graph for AArch64 (link work in progress)" OFF)
    if (NOT ASTIA_AARCH64_GENERIC)
        return()
    endif ()

    # Generic kernel graph.  The sources compile for AArch64; the remaining
    # arch-contract link gaps (address_space, EL0 signal context, platform/gfx
    # stubs) are the next step.
    add_subdirectory(net)
    add_subdirectory(io)
    add_subdirectory(ipc)
    add_subdirectory(core)
    add_subdirectory(crypto)
    add_subdirectory(mm)
    add_subdirectory(fs)
    add_subdirectory(proc)
    add_subdirectory(exec)
    add_subdirectory(dl)
    add_subdirectory(sys)
    add_subdirectory(util)
    add_subdirectory(hw)
    add_subdirectory(gfx)
    add_subdirectory(dev)
    add_subdirectory(input)
    add_subdirectory(log)
    add_subdirectory(initrd)
    add_subdirectory(mod)
    add_subdirectory(init)
    add_subdirectory(acpi)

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
            gfx
            dev
            input
            log
            elf
            initrd
            mod
            boot_aarch64_virt
            acpi
            plat_aarch64_virt
            util
            libcore
            libcore_freestanding
            dbg
            -Wl,--no-whole-archive
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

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
add_subdirectory(exec)
add_subdirectory(dl)
add_subdirectory(sys)
add_subdirectory(util)
add_subdirectory(hw)
add_subdirectory(gfx)
add_subdirectory(dev)
add_subdirectory(input)
add_subdirectory(log)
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
        gfx
        dev
        input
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

# Production kernel entrypoint: initialization only. Hardware assertions
# live in astiakrn_test, which is what the QEMU CTests boot.
add_executable(astiakrn kmain.cpp)
astia_configure_kernel(astiakrn)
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
target_compile_definitions(astiakrn_test PRIVATE ASTIA_RUN_SELFTEST=1
        ASTIA_FRAMEBUFFER_CONSOLE=0)
astia_generate_module_symbols(astiakrn_test)

add_executable(astiakrn_runtime
        test_kmain.cpp
)
astia_configure_kernel(astiakrn_runtime)
astia_generate_module_symbols(astiakrn_runtime)
target_compile_definitions(astiakrn_runtime PRIVATE ASTIA_RUN_SELFTEST=0
        ASTIA_FRAMEBUFFER_CONSOLE=1)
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
        ASTIA_RUN_SELFTEST=0 ASTIA_RUN_LIFECYCLE=0 ASTIA_FRAMEBUFFER_CONSOLE=1)

add_executable(astiakrn_acpi ${ASTIA_KERNEL_SOURCE_DIR}/tests/acpi_kmain.cpp)
astia_configure_kernel(astiakrn_acpi)
astia_generate_module_symbols(astiakrn_acpi)

add_executable(astiakrn_acpi_reject
        ${ASTIA_KERNEL_SOURCE_DIR}/tests/acpi_kmain.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/tests/acpi_test_fixtures.cpp)
astia_configure_kernel(astiakrn_acpi_reject)
astia_generate_module_symbols(astiakrn_acpi_reject)
