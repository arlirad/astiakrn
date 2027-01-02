# The early-boot bring-up image only needs the low-level arch core.  The
# generic-kernel contract (context switch, TLB page_map, IRQ routing, TLS and
# signal stubs) plus the shared common/mips page table are built only for the
# generic graph, so a bring-up image never pulls in the frame allocator.
add_library(arch_mips STATIC
        start.S
        exception.S
        support.cpp
)

# Allegrex (PSP) has no CP0 Count/Compare timer and no TLB: the tick comes
# from the board's system timer, and user memory uses the swap window.
if (PLATFORM STREQUAL "psp")
    target_sources(arch_mips PRIVATE timer_allegrex.cpp)
    target_include_directories(arch_mips PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/psp/arch/mips)
else ()
    target_sources(arch_mips PRIVATE timer.cpp)
endif ()
target_include_directories(arch_mips PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
target_include_directories(arch_mips PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})

if (ASTIA_MIPS_GENERIC)
    target_sources(arch_mips PRIVATE
            context.S
            port.cpp
            interrupts.cpp
            tls.cpp
            signal.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/common/mips/page_table.cpp
    )
    if (PLATFORM STREQUAL "psp")
        target_sources(arch_mips PRIVATE page_map_nommu.cpp)
    else ()
        target_sources(arch_mips PRIVATE
                page_map.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/common/mips/asid.cpp)
    endif ()
    target_include_directories(arch_mips PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/common/mips)
endif ()
