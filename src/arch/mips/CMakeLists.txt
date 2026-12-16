# The early-boot bring-up image only needs the low-level arch core.  The
# generic-kernel contract (context switch, TLB page_map, IRQ routing, TLS and
# signal stubs) plus the shared mips-common page table are built only for the
# generic graph, so a bring-up image never pulls in the frame allocator.
add_library(arch_mips STATIC
        start.S
        exception.S
        timer.cpp
        support.cpp
)
target_include_directories(arch_mips PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
target_include_directories(arch_mips PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})

if (ASTIA_MIPS_GENERIC)
    target_sources(arch_mips PRIVATE
            context.S
            port.cpp
            page_map.cpp
            interrupts.cpp
            tls.cpp
            signal.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips-common/page_table.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips-common/asid.cpp
    )
    target_include_directories(arch_mips PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips-common)
endif ()
