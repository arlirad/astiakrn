add_library(arch_ppc STATIC
        start.S
        vectors.S
        exception.cpp
        runtime.cpp
        tlb.cpp
        timer.cpp
)

target_include_directories(arch_ppc PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
