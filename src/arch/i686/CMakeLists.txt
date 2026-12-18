# i686 (32-bit x86) early-boot architecture port.  The bring-up image links
# this library plus the platform library; the full kernel graph returns
# before reaching here (see src/CMakeLists.txt).
add_library(arch_i686 STATIC
        boot/start.S

        cpu/gdt.S
        cpu/gdt.cpp
        cpu/cpu.cpp
        cpu/context.S
        cpu/context.cpp

        debug/panic.cpp

        platform/platform.cpp

        irq/interrupts.cpp
        irq/isrs.S
        irq/timer.cpp
        irq/hpet.cpp
        ${CMAKE_CURRENT_BINARY_DIR}/isrs_gen.S

        mm/paging.cpp
        mm/layout.cpp

        pci/pci_config.cpp
        pci/pci_mmio.cpp

        support.cpp
)

# The 256 per-vector entry stubs (and their address table) are mechanical;
# gen_isrs.sh emits them so the error-code/vector bookkeeping lives in one
# place instead of 256 hand-written blocks.
add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/isrs_gen.S
        COMMAND sh ${ASTIA_X86_ISR_GENERATOR} 32 ${CMAKE_CURRENT_BINARY_DIR}/isrs_gen.S
        DEPENDS ${ASTIA_X86_ISR_GENERATOR}
        COMMENT "Generating i686 ISR stubs isrs_gen.S"
        VERBATIM
)

target_include_directories(arch_i686 PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/boot
        ${CMAKE_CURRENT_SOURCE_DIR}/cpu
        ${CMAKE_CURRENT_SOURCE_DIR}/irq
        ${CMAKE_CURRENT_SOURCE_DIR}/mm
        ${CMAKE_CURRENT_SOURCE_DIR}/platform
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

# The generic-graph half of the arch contract needs the memory subsystem
# (frame allocator, heap) that the self-contained bring-up stage does not.
if (ASTIA_I686_GENERIC)
    target_sources(arch_i686 PRIVATE
            boot/init.cpp
            mm/page_map.cpp
    )

    target_link_libraries(arch_i686 PUBLIC mm)
endif ()

target_link_libraries(arch_i686 PUBLIC
        arch_x86_common
)
