# ARMv7 boot support.
#
# boot_armv7_virt carries the pieces the generic kernel image needs (generic
# entry, exception dispatch, FDT interpretation, IRQ routing, runtime stubs).
# astia_armv7_bringup is the self-contained early-boot proof image.
add_library(boot_armv7_virt STATIC
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../init.cpp
        arch/armv7/exception.cpp
        fdt.cpp
        generic_boot.cpp
        runtime.cpp
)

target_include_directories(boot_armv7_virt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/armv7-virt
)

target_include_directories(boot_armv7_virt PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7
)

target_link_libraries(boot_armv7_virt PUBLIC libcore)

# Generic-graph platform steps live apart from the shared boot library: the
# bring-up proof image must not pull the heap or page map in.
if (ASTIA_ARMV7_GENERIC)
    add_library(boot_armv7_init STATIC
            generic_irq.cpp
            init_steps.cpp
            arch/armv7/smp.cpp
            arch/armv7/smp_entry.S
    )

    target_include_directories(boot_armv7_init PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/arch/armv7
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/armv7-virt
    )

    target_link_libraries(boot_armv7_init PUBLIC libcore)
endif ()

add_executable(astia_armv7_bringup
        bringup_heap_stub.cpp
        early_main.cpp
        arch/armv7/irq.cpp
        scheduler.cpp
        arch/armv7/user.cpp
        arch/armv7/vfp.cpp
)

target_include_directories(astia_armv7_bringup PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/armv7-virt
)

target_link_libraries(astia_armv7_bringup PRIVATE
        arch_armv7 boot_armv7_virt gcc plat_armv7_virt)

target_compile_options(astia_armv7_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_armv7_bringup PRIVATE
        "-T${ASTIA_LINKER_SCRIPT}"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
        "-Wl,-z,max-page-size=4096"
)

set_target_properties(astia_armv7_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
