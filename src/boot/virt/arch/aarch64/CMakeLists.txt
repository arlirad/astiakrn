# Production AArch64 boot handoff.  For now it only enters the generic kernel;
# the FDT -> astia::boot::boot_info translation and the arch init steps are the
# next step.
add_library(boot_aarch64_virt STATIC
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
        generic_boot.cpp
        boot_handoff.cpp
        arch/aarch64/early_boot.cpp
        fdt.cpp
        init_steps.cpp
        arch/aarch64/smp.cpp
        arch/aarch64/smp_entry.S
        ${CMAKE_CURRENT_SOURCE_DIR}/../init.cpp
)

target_include_directories(boot_aarch64_virt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/aarch64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/aarch64-virt/arch/aarch64
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/aarch64-virt
)

target_include_directories(boot_aarch64_virt PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64
)

target_link_libraries(boot_aarch64_virt PUBLIC libcore hw_serial)

# The generic kernel links the scheduler into this image; the bring-up
# self-test image does not, so the secondary entry only enters the scheduler
# when the generic graph is being built.
if (ASTIA_AARCH64_GENERIC)
    target_compile_definitions(boot_aarch64_virt PRIVATE ASTIA_AARCH64_GENERIC=1)
endif()

# Bring-up self-test image: exception/FDT/GIC/timer/SMP/virtio self-checks.
add_executable(astia_aarch64_bringup
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
        arch/aarch64/exception.cpp
        fdt.cpp
        freestanding_new.cpp
        kmain.cpp
        scheduler.cpp
        arch/aarch64/smp.cpp
        arch/aarch64/smp_entry.S
        virtio_mmio.cpp
)

target_include_directories(astia_aarch64_bringup PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/aarch64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/aarch64-virt/arch/aarch64
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64
)

target_link_libraries(astia_aarch64_bringup PRIVATE arch_aarch64 libcore dbg
        plat_aarch64_virt hw_serial)

target_compile_options(astia_aarch64_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_aarch64_bringup PRIVATE
        "-T${ASTIA_LINKER_SCRIPT}"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
        "-Wl,-z,max-page-size=4096"
)

set_target_properties(astia_aarch64_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
