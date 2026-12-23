# The ppc bring-up image is deliberately self-contained: arch, platform
# constants, and the shared FDT core only.  The frame allocator comes along
# because the kernel-half proof drives the arch page_map, whose user and
# teardown paths reference it.
add_executable(astia_ppc_bringup
        bringup_runtime.cpp
        early_main.cpp
        fdt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
)

# Synthetic vector-entry probes for the return-pair tests.  The bring-up
# image compiles those tests in every configuration (it does not receive
# ASTIA_PPC_GENERIC), but only the standalone image is ever booted.
target_sources(astia_ppc_bringup PRIVATE vector_probe.S)

if (NOT ASTIA_PPC_GENERIC)
    # The standalone bring-up links the arch page_map so the kernel-half proof
    # runs against the same code the generic kernel uses (#530): kernel
    # mappings are global TLB1 windows, so a child address space needs no
    # per-map propagation.
    target_sources(astia_ppc_bringup PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc/page_map.cpp)
endif ()

target_include_directories(astia_ppc_bringup PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/ppc-e500
)

target_link_libraries(astia_ppc_bringup PRIVATE arch_ppc plat_ppc_e500 libcore)

target_compile_options(astia_ppc_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_ppc_bringup PRIVATE
        "-Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR}"
        "-T${ASTIA_LINKER_SCRIPT}"
        "-Wl,--gc-sections"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
)

set_target_properties(astia_ppc_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)

if (ASTIA_PPC_GENERIC)
    # Production ppce500 boot handoff: FDT parse, TLB1 window setup, NS16550
    # console, then the generic kernel entry.  The same early_main.cpp serves
    # the bring-up image, gated on ASTIA_PPC_GENERIC.
    add_library(boot_ppc_virt STATIC
            early_main.cpp
            fdt.cpp
            init_steps.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../init.cpp
    )

    target_include_directories(boot_ppc_virt PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/ppc-e500
            ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
    )

    target_link_libraries(boot_ppc_virt PUBLIC arch_ppc plat_ppc_e500 libcore)
    target_compile_definitions(boot_ppc_virt PRIVATE ASTIA_PPC_GENERIC=1)
endif ()
