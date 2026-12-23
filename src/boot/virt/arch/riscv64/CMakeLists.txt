# RISC-V 64-bit bring-up stage.  The image is deliberately self-contained: it
# links the arch and platform libraries only, not the generic kernel graph.
# In a generic configuration arch_riscv64 is compiled with the frame-allocator
# path, which this image does not link, so the bring-up target is only part of
# the non-generic configuration.
if (NOT ASTIA_RISCV64_GENERIC)
add_executable(astia_riscv64_bringup
        bringup_runtime.cpp
        early_main.cpp
        exception.cpp
        fdt.cpp
        irq.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
)

target_include_directories(astia_riscv64_bringup PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/virt/arch/riscv64
)

target_link_libraries(astia_riscv64_bringup PRIVATE arch_riscv64 plat_riscv64_virt
        libcore)

target_compile_options(astia_riscv64_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_riscv64_bringup PRIVATE
        "-Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR}"
        "-T${ASTIA_LINKER_SCRIPT}"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
        "-Wl,-z,max-page-size=4096"
)

set_target_properties(astia_riscv64_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
endif ()

# Generic handoff image entry used by astiakrn.
if (ASTIA_RISCV64_GENERIC)
    add_library(boot_riscv64_virt STATIC
            generic_boot.cpp
            fdt.cpp
            init_steps.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/init.cpp
    )

    target_include_directories(boot_riscv64_virt PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv64
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/virt/arch/riscv64
    )

    target_link_libraries(boot_riscv64_virt PUBLIC arch_riscv64 plat_riscv64_virt
            libcore)

    # Reusable bring-up initrd: a freestanding /sbin/init that stays resident.
    add_custom_target(riscv64_initrd
            COMMAND ${ASTIA_KERNEL_SOURCE_DIR}/scripts/make-riscv-initrd.sh
                    ${CMAKE_BINARY_DIR}/riscv64-initrd.cpio
            BYPRODUCTS ${CMAKE_BINARY_DIR}/riscv64-initrd.cpio
            COMMENT "Building the RISC-V bring-up initrd")
endif ()
