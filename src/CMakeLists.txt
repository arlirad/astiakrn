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
    if (ARCH STREQUAL "sparc")
        # The SPARC toolchain invokes GNU ld directly because LLD has no SPARC
        # backend.  Do not pass this search path through the compiler driver.
        set(_astia_symbol_search_path -L${ASTIA_KERNEL_SYMBOLS_DIR})
    else ()
        # The attached -Wl form keeps CMake from deduplicating the repeated
        # -L flag into one "-L a b".
        set(_astia_symbol_search_path -Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR})
    endif ()
    target_link_options(${target} PRIVATE
            # -L must precede -T: ld resolves an INCLUDE in the script when
            # it opens it, so the search path has to be known by then.  The
            -L ${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker
            ${_astia_symbol_search_path}
            -T ${ASTIA_LINKER_SCRIPT}
    )
endfunction()

function(astia_generate_module_symbols target)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS
            ${ASTIA_LINKER_SCRIPT}
            ${ASTIA_KERNEL_SYMBOLS_SIZE}
            ${ASTIA_KERNEL_SOURCE_DIR}/scripts/generate_module_symbols.py)
    add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${Python3_EXECUTABLE}
                    ${ASTIA_KERNEL_SOURCE_DIR}/scripts/generate_module_symbols.py
                    $<TARGET_FILE:${target}>
                    ${ASTIA_KERNEL_SYMBOLS_SIZE}
            VERBATIM)
endfunction()

# Core source directories
if (ARCH STREQUAL "sparc64")
    option(ASTIA_SPARC64_GENERIC
            "Build the generic kernel graph for SPARC64 (link work in progress)" OFF)

    add_subdirectory(lib)
    add_subdirectory(arch)
    add_subdirectory(dbg)
    add_subdirectory(plat/sun4u)
    add_subdirectory(boot/sun4u)

    if (NOT ASTIA_SPARC64_GENERIC)
        return()
    endif ()

    # Generic kernel graph.  The sources compile for SPARC64; the remaining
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
            boot_sparc64_sun4u
            acpi
            plat_sparc64_sun4u
            util
            libcore
            libcore_freestanding
            dbg
            -Wl,--no-whole-archive
            # Compiler runtime helpers (__clzdi2, __multi3): compiler-rt has
            # no SPARC backend, the sparc64-elf GCC's libgcc provides them.
            gcc
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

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

    # The ppc64 ET_REL loader cannot execute the resident devfs image reliably
    # yet (astiakrn#422), so the generic pseries kernel links devfs directly
    # and runs its entry in the kernel TOC.  The bring-up image does not.
    if (EXISTS "${ASTIA_KERNEL_SOURCE_DIR}/modules/devfs/devfs.cpp")
        target_sources(astiakrn PRIVATE
                ${ASTIA_KERNEL_SOURCE_DIR}/modules/devfs/devfs.cpp)
    endif ()

    # The ET_REL loader cannot run modules on ppc64 yet (#422), so the SSH MVP
    # links the network stack resident when the external astiamod-* checkouts
    # are present beside the kernel.  Each module keeps its own entry name
    # (they all define `module_main`) and is called from mod/init.cpp.
    function(astia_resident_module_dir name out_var)
        set(_root "${ASTIA_KERNEL_SOURCE_DIR}/../astiamod-${name}")

        if (EXISTS "${_root}/${name}/CMakeLists.txt")
            set(_root "${_root}/${name}")
        endif ()
        if (EXISTS "${_root}/module.yaml")
            set(${out_var} "${_root}" PARENT_SCOPE)
            return()
        endif ()
        set(${out_var} "" PARENT_SCOPE)
    endfunction()

    function(astia_link_module_resident name entry root)
        set(_paths "")

        foreach(_source IN LISTS ARGN)
            list(APPEND _paths ${root}/${_source})
        endforeach ()

        target_sources(astiakrn PRIVATE ${_paths})
        target_include_directories(astiakrn PRIVATE ${root})
        set_source_files_properties(${_paths} PROPERTIES
                COMPILE_DEFINITIONS "module_main=${entry}")
    endfunction()

    set(_astia_resident_modules rtl8139 eth ip udp tcp)
    set(_astia_resident_available TRUE)
    foreach(_name IN LISTS _astia_resident_modules)
        astia_resident_module_dir(${_name} _astia_resident_${_name})
        if (NOT _astia_resident_${_name})
            set(_astia_resident_available FALSE)
        endif ()
    endforeach ()

    if (_astia_resident_available)
        target_compile_definitions(astiakrn PRIVATE ASTIA_PPC64_RESIDENT_NET=1)
        astia_link_module_resident(rtl8139 astia_rtl8139_module_main
                ${_astia_resident_rtl8139}
                rtl8139.cpp rtl8139_selftest.cpp drivers/rtl8139_driver.cpp)
        astia_link_module_resident(eth astia_eth_module_main
                ${_astia_resident_eth}
                eth.cpp link/link.cpp link/driver.cpp)
        astia_link_module_resident(ip astia_ip_module_main
                ${_astia_resident_ip}
                ip.cpp loopback.cpp proto/ipv4.cpp proto/igmp.cpp
                raw/raw_table.cpp raw/raw_socket.cpp raw/raw_socketer.cpp
                proto/reassembly.cpp proto/icmp.cpp discoverers/arp.cpp
                types/address_helper.cpp)
        astia_link_module_resident(udp astia_udp_module_main
                ${_astia_resident_udp}
                udp.cpp socket.cpp udp_socket.cpp socketer.cpp proto/udp.cpp)
        astia_link_module_resident(tcp astia_tcp_module_main
                ${_astia_resident_tcp}
                tcp.cpp socket.cpp socketer.cpp proto/tcp.cpp)
    endif ()

    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

    return()
endif ()

if (ARCH STREQUAL "armv7")
    option(ASTIA_ARMV7_GENERIC
            "Build the generic kernel graph for ARMv7 (link work in progress)" OFF)
    option(ASTIA_SUN4I_GENERIC
            "Build the generic kernel graph for the Allwinner A10 (link work in progress)"
            OFF)
    option(ASTIA_SUN4I_LCD
            "Bring up the A10 LCD scanout on hardware (QEMU's cubieboard has no display)"
            OFF)
    option(ASTIA_SUN4I_LCD_RAM
            "With ASTIA_SUN4I_LCD: skip the DE/TCON registers and render into the reserved RAM buffer, so QEMU can test the console path"
            OFF)
    option(ASTIA_SUN4I_LCD_ADOPT
            "With ASTIA_SUN4I_LCD: reuse U-Boot's already-running scanout and only point the frontend DMA at the kernel framebuffer"
            OFF)
    option(ASTIA_SUN4I_USB
            "Bring up the A10 USB PHY and the EHCI/OHCI host clocks (QEMU's cubieboard does not model the PHY)"
            OFF)

    # The shared arch contract (real page map from the allocator instead of
    # the boot arena) is keyed off ASTIA_ARMV7_GENERIC; the sun4i graph opts
    # into the same contract without declaring the virt platform generic.
    if (PLATFORM STREQUAL "sun4i" AND ASTIA_SUN4I_GENERIC)
        set(ASTIA_ARMV7_GENERIC ON)
    endif ()

    add_subdirectory(lib)
    add_subdirectory(arch)
    add_subdirectory(dbg)

    if (PLATFORM STREQUAL "sun4i")
        add_subdirectory(plat/sun4i)
        add_subdirectory(boot/sun4i)
        set(_armv7_platform plat_sun4i)
        set(_armv7_boot boot_sun4i)
        set(_armv7_boot_init boot_sun4i_init)
        set(_armv7_generic ${ASTIA_SUN4I_GENERIC})
    else ()
        add_subdirectory(plat/virt)
        add_subdirectory(boot/virt)
        set(_armv7_platform plat_armv7_virt)
        set(_armv7_boot boot_armv7_virt)
        set(_armv7_boot_init boot_armv7_init)
        set(_armv7_generic ${ASTIA_ARMV7_GENERIC})
    endif ()

    if (NOT _armv7_generic)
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
            ${_armv7_boot}
            ${_armv7_boot_init}
            acpi
            ${_armv7_platform}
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
    add_subdirectory(plat/pc)
    add_subdirectory(boot/pc)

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

    # The kernel must export the 64-bit arithmetic helpers modules may need
    # even when no kernel code pulls them from libgcc (otherwise the module
    # symbol table lacks them and a module fails to load with error=7).
    target_link_options(astiakrn PRIVATE
            "-Wl,--undefined=__udivdi3"
            "-Wl,--undefined=__umoddi3"
            "-Wl,--undefined=__udivmoddi4"
            "-Wl,--undefined=__divdi3"
            "-Wl,--undefined=__moddi3"
            "-Wl,--undefined=__muldi3"
            "-Wl,--undefined=__ashldi3"
            "-Wl,--undefined=__ashrdi3"
            "-Wl,--undefined=__lshrdi3")

    return()
endif ()

if (ARCH STREQUAL "mips")
    option(ASTIA_MIPS_GENERIC
            "Build the generic kernel graph for MIPS (link work in progress)" OFF)

    # Allegrex (PSP) differs from MIPS32r2 in the shared arch code: EBase is
    # CP0 25, there is no TLB, no `wait`, no UserLocal/rdhwr.
    if (PLATFORM STREQUAL "psp")
        add_compile_definitions(ASTIA_MIPS_ALLEGREX=1)
    endif ()

    add_subdirectory(arch)
    add_subdirectory(plat/${PLATFORM})
    add_subdirectory(boot/${BOOT})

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
            boot_mips_${BOOT}
            acpi
            plat_mips_${PLATFORM}
            util
            libcore
            libcore_freestanding
            dbg
            -Wl,--no-whole-archive
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

    # Same ISA check and IPL packing as astia_psp_bringup. The initrd rides
    # in the same blocks because the IPL loader is the only way in.
    if (PLATFORM STREQUAL "psp")
        set(ASTIA_PSP_INITRD "" CACHE FILEPATH
                "initrd packed into astiakrn.kbooti after the kernel image")
        set(_psp_initrd_args)

        if (ASTIA_PSP_INITRD)
            set(_psp_initrd_args --initrd ${ASTIA_PSP_INITRD})
            set_property(TARGET astiakrn APPEND PROPERTY LINK_DEPENDS ${ASTIA_PSP_INITRD})
        endif ()

        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        add_custom_command(TARGET astiakrn POST_BUILD
                COMMAND ${Python3_EXECUTABLE}
                        ${ASTIA_KERNEL_SOURCE_DIR}/scripts/psp/check-allegrex-isa.py
                        $<TARGET_FILE:astiakrn>
                COMMAND ${Python3_EXECUTABLE} ${ASTIA_KERNEL_SOURCE_DIR}/scripts/psp/mkkbooti.py
                        --skip-zero ${_psp_initrd_args}
                        $<TARGET_FILE:astiakrn> $<TARGET_FILE:astiakrn>.kbooti
                VERBATIM)
    endif ()

    return()
endif ()

if (ARCH STREQUAL "mips64")
    option(ASTIA_MIPS64_GENERIC
            "Build the generic kernel graph for MIPS64 (link work in progress)" OFF)
    option(ASTIA_MIPS64_SYSCALL_CANARY
            "Paint and verify the syscall exception save area (debug)" OFF)

    if (ASTIA_MIPS64_SYSCALL_CANARY)
        add_compile_definitions(ASTIA_MIPS64_SYSCALL_CANARY=1)
    endif ()

    add_subdirectory(lib)
    add_subdirectory(dbg)
    add_subdirectory(arch)
    add_subdirectory(plat/malta)
    add_subdirectory(boot/malta)

    if (NOT ASTIA_MIPS64_GENERIC)
        return()
    endif ()

    # Generic kernel graph.  The arch contract is being filled in port by
    # port, so this branch starts as the M0 link inventory.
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
            boot_malta
            acpi
            plat_malta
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

if (ARCH STREQUAL "ppc")
    option(ASTIA_PPC_GENERIC
            "Build the generic kernel graph for 32-bit PowerPC (link work in progress)"
            OFF)

    add_subdirectory(lib)
    add_subdirectory(arch)
    add_subdirectory(dbg)
    add_subdirectory(plat/ppc-e500)
    add_subdirectory(boot/virt)

    if (NOT ASTIA_PPC_GENERIC)
        return()
    endif ()

    # Generic kernel graph.  The sources compile for 32-bit big-endian
    # PowerPC; the arch-contract surface (page_map over TLB1, decrementer
    # timer, 16550 console, ppc context switch) lives in src/arch/ppc and
    # src/boot/virt/arch/ppc.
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
    add_subdirectory(plat/virt)
    add_subdirectory(boot/virt)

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
    add_subdirectory(plat/virt)
    add_subdirectory(boot/virt)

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
    add_subdirectory(plat/sun4m)
    add_subdirectory(boot/sun4m)

    option(ASTIA_SPARC_GENERIC "Build the generic kernel graph for SPARC" OFF)
    if (NOT ASTIA_SPARC_GENERIC)
        return()
    endif ()

    # Generic kernel graph for the SPARC V8 sun4m port, mirroring the AArch64
    # composition.  The arch contract is filled in src/arch/sparc; the boot
    # layer enters the generic kernel from the Sun romvec handoff.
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

    # The SPARC link rule invokes GNU ld directly (no LLVM linker implements
    # SPARC), so the whole-archive switches are ld options, not -Wl, passthrough.
    set(_astia_kernel_libs
            --whole-archive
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
            boot_sparc_sun4m
            acpi
            plat_sparc_sun4m
            util
            libcore
            libcore_freestanding
            dbg
            --no-whole-archive
    )

    add_executable(astiakrn kmain.cpp)
    astia_configure_kernel(astiakrn)
    astia_generate_module_symbols(astiakrn)

    return()
endif ()

if (ARCH STREQUAL "aarch64")
    add_subdirectory(lib)
    add_subdirectory(hw/serial)
    add_subdirectory(arch)
    add_subdirectory(dbg)
    add_subdirectory(plat/virt)
    add_subdirectory(boot/virt)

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
if (ASTIA_PAGE_MAP_BENCH AND ARCH STREQUAL "x86_64")
    target_sources(astiakrn_test PRIVATE test/page_map_bench_x86_64.cpp)
endif ()
astia_configure_kernel(astiakrn_test)
target_compile_definitions(astiakrn_test PRIVATE ASTIA_FRAMEBUFFER_CONSOLE=0)
if (ASTIA_PAGE_MAP_BENCH)
    target_compile_definitions(astiakrn_test PRIVATE
            ASTIA_PAGE_MAP_BENCH=1
            ASTIA_RUN_SELFTEST=0
            ASTIA_RUN_LIFECYCLE=0)
else ()
    target_compile_definitions(astiakrn_test PRIVATE ASTIA_RUN_SELFTEST=1)
endif ()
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
