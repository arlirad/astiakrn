# RISC-V 32-bit bring-up stage.  The image is deliberately self-contained: it
# links the arch and platform libraries only, not the generic kernel graph.
add_executable(astia_riscv32_bringup
        bringup_runtime.cpp
        early_main.cpp
        exception.cpp
        fdt.cpp
        irq.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
)

target_include_directories(astia_riscv32_bringup PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv32
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/virt/arch/riscv32
)

target_link_libraries(astia_riscv32_bringup PRIVATE arch_riscv32 plat_riscv32_virt
        libcore)

target_compile_options(astia_riscv32_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_riscv32_bringup PRIVATE
        "-Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR}"
        "-T${ASTIA_LINKER_SCRIPT}"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
        "-Wl,-z,max-page-size=4096"
)

set_target_properties(astia_riscv32_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)

# Generic handoff image entry used by astiakrn.
if (ASTIA_RISCV32_GENERIC)
    add_library(boot_riscv32_virt STATIC
            generic_boot.cpp
            fdt.cpp
            init_steps.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/init.cpp
    )

    target_include_directories(boot_riscv32_virt PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv32
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/virt/arch/riscv32
    )

    target_link_libraries(boot_riscv32_virt PUBLIC arch_riscv32 plat_riscv32_virt
            libcore)

    if (ASTIA_RISCV32_GENERIC)
        # Reusable bring-up initrd: a freestanding /sbin/init that stays
        # resident.
        add_custom_target(riscv32_initrd
                COMMAND ${ASTIA_KERNEL_SOURCE_DIR}/scripts/make-riscv32-initrd.sh
                        ${CMAKE_BINARY_DIR}/riscv32-initrd.cpio
                BYPRODUCTS ${CMAKE_BINARY_DIR}/riscv32-initrd.cpio
                COMMENT "Building the RISC-V 32-bit bring-up initrd")
    endif ()
endif ()
