add_library(arch_mips64 STATIC
        start.S
        vectors.S
        context.S
        context.cpp
        timer.cpp
        tlb.cpp
        support.cpp
)
target_include_directories(arch_mips64 PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
