add_library(arch_sparc STATIC
        start.S
        trap.S
        irq_entry.S
        window.S
        mmu.cpp
)

target_include_directories(arch_sparc PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
