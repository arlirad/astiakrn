add_library(arch_mips STATIC
        start.S
        exception.S
        timer.cpp
        support.cpp
)
target_include_directories(arch_mips PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
